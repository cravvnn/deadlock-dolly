#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cstdio>
#include <io.h>
#include <fcntl.h>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "dolly_video.hpp"
#include "dolly_video_math.hpp"
#include "dolly_capture_estimate.hpp"
#include "dolly_encoder_error.hpp"
#include "dolly_capture_timing.hpp"
#include "dolly_depth_scene.hpp"
#include "dolly_depth_sequence.hpp"
#include "dolly_dx11_device_sentinel.hpp"
#include "dolly_exr_writer.hpp"
#include "dolly_cryptomatte.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_linear_accum_dx11.hpp"
#include "dolly_media.hpp"
#include "dolly_odt_hlsl.hpp"
#include "dolly_odt_hlsl.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_sound_capture.hpp"
#include "dolly_shutter.hpp"
#include "dolly_shutter_dx11.hpp"
#include <cmath>

namespace dolly::video {
namespace {
constexpr unsigned kSlots = 3;
constexpr std::size_t kCameraFrameLimit = 262144;
constexpr std::uint64_t kMemoryLimit = 2048ULL * 1024 * 1024;
constexpr UINT kMaxDimension = 8192;
template <class T> struct Com {
    T* p = nullptr;
    ~Com() { reset(); }
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    T** put() {
        reset();
        return &p;
    }
    void reset() {
        if (p) {
            p->Release();
            p = nullptr;
        }
    }
    T* operator->() const { return p; }
};
template <class T> bool load_function(HMODULE module, const char* name, T& result) noexcept {
    const FARPROC address = GetProcAddress(module, name);
    static_assert(sizeof(address) == sizeof(result), "Windows function pointer width");
    std::memcpy(&result, &address, sizeof(result));
    return result != nullptr;
}
struct MediaApi {
    HMODULE platform = nullptr, readwrite = nullptr;
    decltype(&::MFStartup) MFStartup = nullptr;
    decltype(&::MFShutdown) MFShutdown = nullptr;
    decltype(&::MFCreateFile) MFCreateFile = nullptr;
    decltype(&::MFCreateAttributes) MFCreateAttributes = nullptr;
    decltype(&::MFCreateMediaType) MFCreateMediaType = nullptr;
    decltype(&::MFCreateMemoryBuffer) MFCreateMemoryBuffer = nullptr;
    decltype(&::MFCreateSample) MFCreateSample = nullptr;
    decltype(&::MFCreateSinkWriterFromURL) MFCreateSinkWriterFromURL = nullptr;
    bool load() noexcept {
        platform = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        readwrite = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!platform || !readwrite)
            return false;
        return load_function(platform, "MFStartup", MFStartup) &&
               load_function(platform, "MFShutdown", MFShutdown) &&
               load_function(platform, "MFCreateFile", MFCreateFile) &&
               load_function(platform, "MFCreateAttributes", MFCreateAttributes) &&
               load_function(platform, "MFCreateMediaType", MFCreateMediaType) &&
               load_function(platform, "MFCreateMemoryBuffer", MFCreateMemoryBuffer) &&
               load_function(platform, "MFCreateSample", MFCreateSample) &&
               load_function(readwrite, "MFCreateSinkWriterFromURL", MFCreateSinkWriterFromURL);
    }
    void unload() noexcept {
        if (readwrite) {
            FreeLibrary(readwrite);
            readwrite = nullptr;
        }
        if (platform) {
            FreeLibrary(platform);
            platform = nullptr;
        }
    }
    ~MediaApi() { unload(); }
};
struct FrameStamp {
    double phase = -1;
    bool native = false;
    bool has_camera = false;
    CameraSample camera{};
    double capture_time = 0;
    MovieAudioSample audio{};
};
struct CameraFrame {
    std::uint64_t frame = 0;
    double video_time = 0, phase = 0;
    CameraSample camera{};
    double capture_time = 0;
};
struct CpuFrame {
    FrameStamp stamp;
    std::vector<std::uint8_t> pixels;
    std::uint64_t pts = 0;
    depth::RawFrame depth;
    hdr_tap::CapturedFrame hdr;
    crypto::CapturedFrame crypto;
};
struct Session {
    std::wstring path;
    std::wstring staging;
    std::uint32_t fps = 30, bitrate = 20000000;
    Encoder encoder = Encoder::media_foundation;
    Codec codec = Codec::auto_select;
    std::uint32_t quality = 0, preset = 0;
    bool fixed_step = false;
    Plate plate = Plate::Unspecified;
    bool clean_world_plate = false;
    bool depth_enabled = false;
    bool depth_exr = false;
    std::uint32_t aov_mask = 0;
    std::uint32_t aov_flags = 0;
    std::uint32_t aov_tap_mode = 0;
    std::uint32_t aov_compression = 1;
    std::uint32_t aov_tile_size = 0;
    float aov_exposure_scale = 0.0f;
    std::wstring aov_dir;
    std::wstring crypto_dir;
    std::atomic<std::uint64_t> aov_written{0}, aov_failed{0};
    std::atomic<std::uint64_t> crypto_written{0}, crypto_failed{0};
    std::uint32_t aov_width = 0, aov_height = 0, aov_last_tap = 0;
    std::uint32_t crypto_width = 0, crypto_height = 0, crypto_max_ids = 0;
    float aov_max_lum = 0.0f, aov_max_frac_gt1 = 0.0f;
    bool aov_proven_hdr = false;
    bool aov_dir_ready = false;
    bool crypto_dir_ready = false;
    std::vector<std::uint16_t> norm_xyz_scratch;
    unsigned hdr_warmup_skipped = 0;
    bool aov_needs_hdr_tap() const noexcept {
        return (aov_mask &
                (aov::kMaskBeautyHdr | aov::kMaskNormalWs | aov::kMaskEmission |
                 aov::kMaskShadows)) != 0;
    }
    bool aov_needs_crypto() const noexcept {
        return (aov_mask & aov::kMaskCryptoAny) != 0;
    }
    bool aov_needs_any_exr() const noexcept {
        return aov_needs_hdr_tap() || aov_needs_crypto();
    }
    bool shot_only = false;
    bool white_clear = false;
    bool camera_enabled = false;
    bool camera_only = false;
    std::uint64_t camera_view_serial = 0;
    const char* camera_partial = nullptr;
    std::uint32_t max_frames = 0;
    shutter::Plan shutter;
    std::uint32_t shutter_angle = 180;
    bool shutter_float32 = true;
    bool shutter_linear = false;
    std::uint32_t odt_mode = 0;
    std::uint32_t lut_shaper = 0;
    bool shutter_uses_linear() const noexcept {
        return shutter.active() && shutter::accumulates(plate) &&
               plate != Plate::EffectsBlack && plate != Plate::EffectsWhite &&
               (aov_needs_hdr_tap() || shutter_linear);
    }
    std::wstring depth_directory, depth_video_path;
    ShotRange shot;
    ShotClockTrace shot_clock;
    std::vector<CameraFrame> camera_trace;
    std::vector<MovieAudioSample> audio_trace;
    const char* audio_partial = nullptr;
    CaptureTrace capture_trace;
    depth::Sequence depth_output;
    std::wstring ffmpeg;
    std::uint32_t width = 0, height = 0;
    bool rgba = false;
    std::atomic<bool> configured{false}, ready{false}, stopping{false}, cancel{false}, done{false};
    std::atomic<unsigned> producer_active{0};
    std::atomic<State> state{State::starting};
    std::atomic<HRESULT> error{S_OK};
    std::atomic<const wchar_t*> error_text{L""};
    wchar_t error_buffer[256]{};
    std::atomic<std::uint64_t> written{0}, dropped{0}, duration{0};
    std::atomic<std::uint64_t> depth_skips{0}, depth_skip_since{0}, scene_skip_since{0};
    std::atomic<double> depth_last_replay{-2.0};
    std::atomic<double> shot_last_replay{-1.0};
    std::atomic<std::uint64_t> capture_calls{0}, capture_not_ready{0}, capture_preplay{0},
        capture_scene_skips{0}, capture_dropped{0}, capture_submitted{0}, capture_produced{0};
    CpuFrame cpu[kSlots];
    std::atomic<std::uint64_t> produced{0}, consumed{0}, gpu_pending{0};
    std::atomic<std::uint64_t> first_qpc{0}, stop_qpc{0};
    std::uint64_t frequency = 1;
    std::mutex wait_mutex;
    std::condition_variable wake;
    std::mutex child_mutex;
    ChildRegistry<HANDLE, 2> children;
    std::mutex stall_mutex;
    std::condition_variable stall_wake;
    std::atomic<bool> inputs_closed{false};
    std::atomic<std::uint64_t> pipe_writes{0};
    std::atomic<std::uint64_t> closing_at{0};
};
struct GpuSlot {
    FrameStamp stamp;
    Com<ID3D11Texture2D> staging;
    std::uint64_t pts = 0;
    depth::RawFrame depth;
    bool depth_ready = false;
    hdr_tap::CapturedFrame hdr;
    crypto::CapturedFrame crypto;
};
// One open motion-blur output frame (B-18). Present/Resize lock only.
struct SubFrame {
    std::uint32_t index = 0, added = 0, crypto_added = 0;
    float weight_sum = 0.0f, crypto_weight_sum = 0.0f;
    hdr_tap::TapPoint last_tap_point = hdr_tap::TapPoint::None;
    bool void_frame = false, sharp_taken = false, resolved = false;
    MovieAudioSample audio_first{};
    bool has_audio_first = false;
};
struct RenderResources {
    // These objects are touched only under the caller's Present/Resize lock.
    std::shared_ptr<Session> owner;
    IDXGISwapChain* swapchain = nullptr;
    ID3D11Device* device = nullptr;
    GpuSlot slots[kSlots];
    Com<ID3D11Texture2D> resolved;
    D3D11_TEXTURE2D_DESC description{};
    std::uint64_t submitted = 0, drained = 0;
    Cadence cadence;
    depth::Readback depth_queue;
    shutter_dx11::Accumulator accumulator;
    linear_accum_dx11::Accumulator linear_accumulator;
    SubFrame sub;
    std::uint64_t last_shutter_movie_take = 0;
    std::uint64_t last_shutter_movie_frame = 0;
    void clear() noexcept {
        for (auto& slot : slots) {
            slot.staging.reset();
            slot.depth = {};
            slot.depth_ready = false;
            slot.hdr = {};
            slot.crypto = {};
        }
        depth_queue.reset();
        resolved.reset();
        accumulator.release();
        linear_accumulator.release();
        sub = {};
        last_shutter_movie_take = 0;
        last_shutter_movie_frame = 0;
        if (owner)
            owner->gpu_pending.store(0, std::memory_order_release);
        owner.reset();
        swapchain = nullptr;
        device = nullptr;
        description = {};
        submitted = drained = 0;
        cadence = {};
    }
};
std::mutex control_mutex;
std::shared_ptr<Session> current;
std::thread* encoder_thread = nullptr;
std::atomic<unsigned> deferred_stop{0};
std::atomic<std::uint64_t> deferred_stop_qpc{0};
std::atomic<std::uint64_t> gCaptureAttempts{0}, gCaptureNoLock{0};
struct CachedStatus {
    std::atomic<State> state{State::idle};
    std::atomic<std::uint32_t> width{0}, height{0}, fps{0}, error_code{0};
    std::atomic<std::uint64_t> written{0}, dropped{0}, duration{0}, first_qpc{0}, frequency{0};
    std::atomic<bool> depth{false};
    std::atomic<bool> hdr_tap{false};
    std::atomic<std::uint32_t> hdr_tap_mode{0};
    std::atomic<bool> hdr_tap_require_proof{true};
    std::atomic<std::uint32_t> crypto_mask{0};
    std::atomic<bool> white_clear{false};
    std::atomic<bool> shot_only{false};
    std::atomic<bool> fixed_step{false};
    std::atomic<std::uint8_t> plate{0};
    std::atomic<bool> clean_world_plate{false};
    std::atomic<std::uint32_t> shutter_samples{1}, shutter_sub_steps{1}, shutter_sharp{0};
    std::atomic<bool> shutter_centered{false}, shutter_linear{false};
} cached;
std::atomic<std::uint64_t> gAovExrWritten{0}, gAovExrFailed{0};
// Validation failure reported by start() when options are out of bounds while
// no recording is active. Points only to immortal string literals.
std::atomic<const wchar_t*> gStartError{L""};
bool reject_start_locked(const wchar_t* message) noexcept {
    if (!current || current->done.load(std::memory_order_acquire)) {
        gStartError.store(message ? message : L"", std::memory_order_release);
        cached.error_code.store(std::uint32_t(E_INVALIDARG), std::memory_order_release);
    }
    return false;
}
bool reject_start(const wchar_t* message) noexcept {
    std::lock_guard<std::mutex> lock(control_mutex);
    return reject_start_locked(message);
}
// The take whose error text the cached snapshot reports. Holding it keeps a
// composed error_buffer alive for lock-free readers after start() replaces it.
std::shared_ptr<const Session> cached_owner;
// A finished take's plate must never linger in the lock-free fallback that
// current_plate() / clean_world_plate() read while the control lock is busy.
void clear_cached_plate(const Session* finished) noexcept {
    const auto owner = std::atomic_load(&cached_owner);
    if (owner && owner.get() != finished)
        return;
    cached.plate.store(static_cast<std::uint8_t>(Plate::Unspecified), std::memory_order_release);
    cached.clean_world_plate.store(false, std::memory_order_release);
    cached.fixed_step.store(false, std::memory_order_release);
    cached.hdr_tap.store(false, std::memory_order_release);
    hdr_tap::set_recording_armed(false);
    cached.crypto_mask.store(0u, std::memory_order_release);
    player_capture::crypto_set_armed(false, 0u);
    cached.fps.store(0, std::memory_order_release);
    cached.shutter_samples.store(1, std::memory_order_release);
    cached.shutter_sub_steps.store(1, std::memory_order_release);
    cached.shutter_sharp.store(0, std::memory_order_release);
    cached.shutter_centered.store(false, std::memory_order_release);
    cached.shutter_linear.store(false, std::memory_order_release);
}
RenderResources gpu;
std::atomic<ResolveHook> gResolveHook{nullptr};
std::atomic<LutProviderHook> gLutProviderHook{nullptr};
// Published by the bridge for every successful Mode::Play path evaluation.
// The recorder pairs frames with the native authored path directly instead of
// the editor config round trip, which keeps separate layer takes aligned.
std::atomic<bool> gPathPlaying{false};
std::atomic<bool> gPathCompleted{false};
std::atomic<double> gPathPhase{0};
// The camera applied with gPathPhase. Seven doubles cannot be one atomic, so a
// short mutex keeps a capture from pairing one frame's position with another's.
std::mutex gCameraMutex;
CameraSample gCamera{};
bool gCameraValid = false;
double gCameraPhase = -1;
std::uint64_t gCameraSerial = 0;

std::uint64_t now_qpc() noexcept {
    LARGE_INTEGER result{};
    QueryPerformanceCounter(&result);
    return std::uint64_t(result.QuadPart);
}
void terminate_children(Session& s) noexcept {
    std::lock_guard<std::mutex> lock(s.child_mutex);
    s.children.stop([](HANDLE process) { TerminateProcess(process, 1); });
}
std::atomic<double> learned_rates[estimate::kRateKinds]{};
void remember_capture_rate(const Session& s) noexcept {
    if (!s.fixed_step || s.camera_only ||
        (s.plate != Plate::Unspecified && s.plate != Plate::Color))
        return;
    const double rate = estimate::capture_rate(
        s.written.load(std::memory_order_acquire),
        estimate::elapsed(s.first_qpc.load(std::memory_order_acquire),
                          s.stop_qpc.load(std::memory_order_acquire), s.frequency));
    if (rate > 0)
        learned_rates[estimate::rate_kind(s.depth_enabled, s.depth_exr)].store(
            rate * double(s.shutter.sub_steps), std::memory_order_relaxed);
}
void notify_one_locked(Session& s) noexcept {
    { std::lock_guard<std::mutex> lock(s.wait_mutex); }
    s.wake.notify_one();
}
void notify_all_locked(Session& s) noexcept {
    { std::lock_guard<std::mutex> lock(s.wait_mutex); }
    s.wake.notify_all();
}
void set_state(Session& s, State next) noexcept {
    s.state.store(next, std::memory_order_release);
}
void request_stop(Session& s, bool cancel) noexcept {
    if (cancel) {
        s.cancel.store(true, std::memory_order_release);
        terminate_children(s);
    }
    std::uint64_t unset = 0;
    s.stop_qpc.compare_exchange_strong(unset, now_qpc());
    s.stopping.store(true, std::memory_order_release);
    notify_one_locked(s);
}
void apply_deferred_stop(Session& s) noexcept {
    const auto request = deferred_stop.exchange(0, std::memory_order_acq_rel);
    if (!request)
        return;
    auto timestamp = deferred_stop_qpc.exchange(0);
    if (!timestamp)
        timestamp = now_qpc();
    std::uint64_t unset = 0;
    s.stop_qpc.compare_exchange_strong(unset, timestamp);
    request_stop(s, request == 2);
}
// Stop barrier with capture()'s and reset_resources()'s ProducerScope
// (VideoCompleteness.tla). This is a store/load handshake on both sides
// (ready, then producer_active; and producer_active, then ready), so all four
// operations are seq_cst: with release/acquire each side may read the other's
// stale value and a producer could publish a frame or late fault after the
// encoder's drain and gpu_pending exchange.
struct ProducerScope {
    Session& session;
    bool ok = false;
    explicit ProducerScope(Session& value) noexcept : session(value) {
        session.producer_active.fetch_add(1, std::memory_order_seq_cst);
        ok = session.ready.load(std::memory_order_seq_cst);
    }
    ~ProducerScope() { session.producer_active.fetch_sub(1, std::memory_order_release); }
    ProducerScope(const ProducerScope&) = delete;
    ProducerScope& operator=(const ProducerScope&) = delete;
    bool admitted() const noexcept { return ok; }
};
void quiesce_producers(Session& s) noexcept {
    s.ready.store(false, std::memory_order_seq_cst);
    while (s.producer_active.load(std::memory_order_seq_cst))
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
bool decide_cancel(Session& s) noexcept {
    apply_deferred_stop(s);
    return s.cancel.load(std::memory_order_acquire);
}
// The published error text must stay valid after the caller's frame returns:
// several failure paths format into a local buffer, and the Python side reads
// the message later on its poll cadence.
void publish_error(Session& s, HRESULT hr, const wchar_t* message, std::size_t length) noexcept {
    HRESULT empty = S_OK;
    if (s.error.compare_exchange_strong(empty, FAILED(hr) ? hr : E_FAIL)) {
        const auto count = std::min<std::size_t>(message ? length : 0, 255);
        if (count)
            std::wmemcpy(s.error_buffer, message, count);
        s.error_buffer[count] = 0;
        s.error_text.store(s.error_buffer, std::memory_order_release);
    }
    terminate_children(s);
    request_stop(s, false);
}
void fail(Session& s, HRESULT hr, const wchar_t* message) noexcept {
    publish_error(s, hr, message, message ? wcsnlen(message, 255) : 0);
}
void publish_take(Session& s) noexcept {
    if (s.staging == s.path ||
        MoveFileExW(s.staging.c_str(), s.path.c_str(), MOVEFILE_WRITE_THROUGH))
        return;
    const auto error = GetLastError();
    try {
        const auto slash = s.staging.find_last_of(L"\\/");
        const std::wstring message =
            L"The take was recorded but kept as " +
            s.staging.substr(slash == std::wstring::npos ? 0 : slash + 1) +
            (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS
                 ? L" because a file with the final name appeared during recording."
                 : L" because it could not be renamed.");
        publish_error(s, HRESULT_FROM_WIN32(error), message.c_str(), message.size());
    } catch (...) {
        fail(s, HRESULT_FROM_WIN32(error), L"The take was recorded but could not be renamed.");
    }
}
bool active(State state) noexcept {
    return state == State::starting || state == State::recording || state == State::finalizing;
}
template <class Write>
bool publish_sidecar(const Session& s, const std::wstring& destination, Write write) noexcept {
    std::wstring temporary;
    bool owned = false;
    try {
        temporary = destination + L".pending-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                    std::to_wstring(s.first_qpc.load());
        HANDLE handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return false;
        owned = true;
        const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_BINARY);
        if (fd < 0) {
            CloseHandle(handle);
            DeleteFileW(temporary.c_str());
            return false;
        }
        std::FILE* file = _fdopen(fd, "wb");
        if (!file) {
            _close(fd);
            DeleteFileW(temporary.c_str());
            return false;
        }
        write(file);
        const bool flushed = std::fflush(file) == 0 && std::ferror(file) == 0 && _commit(fd) == 0;
        const bool closed = std::fclose(file) == 0;
        const bool published =
            flushed && closed &&
            MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
        if (!published)
            DeleteFileW(temporary.c_str());
        return published;
    } catch (...) {
        if (owned)
            DeleteFileW(temporary.c_str());
        return false;
    }
}
bool write_shot_sidecar(const Session& s) noexcept {
    std::string leaf;
    try {
        const auto slash = s.path.find_last_of(L"\\/");
        const auto* base =
            slash == std::wstring::npos ? s.path.c_str() : s.path.c_str() + slash + 1;
        const int size = WideCharToMultiByte(CP_UTF8, 0, base, -1, nullptr, 0, nullptr, nullptr);
        if (size > 1) {
            leaf.resize(std::size_t(size - 1));
            WideCharToMultiByte(CP_UTF8, 0, base, -1, leaf.data(), size, nullptr, nullptr);
        }
        return publish_sidecar(s, s.path + L".shot.json", [&](std::FILE* file) {
            const auto frames = static_cast<unsigned long long>(s.written.load(std::memory_order_acquire));
            const auto duration = double(s.duration.load(std::memory_order_acquire)) / 10000000.0;
            const auto first = static_cast<unsigned long long>(s.shot.first);
            const auto last = static_cast<unsigned long long>(s.shot.last);
            std::fprintf(file,
                         "{\n  \"format\": \"deadlock-dolly-shot\",\n  \"version\": 1,\n"
                         "  \"video_file\": \"%s\",\n  \"fps\": %u,\n  \"fixed_step\": %s,\n"
                         "  \"frames_written\": %llu,\n  \"duration_seconds\": %.7f,\n"
                         "  \"first_frame\": %llu,\n  \"last_frame\": %llu,\n"
                         "  \"first_replay_time\": %.9f,\n  \"last_replay_time\": %.9f,\n",
                         leaf.c_str(), s.fps, s.fixed_step ? "true" : "false", frames, duration, first,
                         last, s.shot.first_time, s.shot.last_time);
            std::fprintf(file,
                         "  \"clock_native_frames\": %llu,\n  \"clock_fallback_frames\": %llu,\n"
                         "  \"clock_samples_limit\": %zu,\n  \"clock_samples\": [",
                         static_cast<unsigned long long>(s.shot_clock.native_frames),
                         static_cast<unsigned long long>(s.shot_clock.fallback_frames),
                         s.shot_clock.samples.size());
            for (std::size_t i = 0; i < s.shot_clock.count; ++i) {
                const auto& sample = s.shot_clock.samples[i];
                std::fprintf(file, "%s\n    {\"frame\": %llu, \"phase\": %.9f, \"source\": \"%s\"}",
                             i ? "," : "", static_cast<unsigned long long>(sample.frame), sample.phase,
                             sample.native ? "native" : "editor");
            }
            std::fprintf(file, "\n  ],\n  \"capture_qpc_frequency\": %llu,\n  \"capture_samples\": [",
                         static_cast<unsigned long long>(s.frequency));
            for (std::size_t i = 0; i < s.capture_trace.size; ++i) {
                const auto& t = s.capture_trace.samples[i];
                std::fprintf(file,
                             "%s\n    {\"entry\": %llu, \"readback\": %llu, \"end\": %llu, "
                             "\"phase\": %.9f, \"pending\": %u, \"outcome\": %u, \"missed\": %llu}",
                             i ? "," : "", static_cast<unsigned long long>(t.entry),
                             static_cast<unsigned long long>(t.readback),
                             static_cast<unsigned long long>(t.end), t.phase, t.pending,
                             static_cast<unsigned>(t.outcome), static_cast<unsigned long long>(t.missed));
            }
            if (s.shutter.active())
                std::fprintf(file,
                             "\n  ],\n  \"shutter\": {\"samples\": %u, \"sub_steps\": %u, "
                             "\"angle\": %u, \"sharp_sub_frame\": %u, \"accumulated\": %s, "
                             "\"weight\": \"%s\", \"centered\": %s, \"space\": \"linear\", "
                             "\"source\": \"%s\", \"odt\": \"%s\", \"float32\": %s},\n"
                             "  \"movie_audio\": {\"version\": 1, \"complete\": %s, "
                             "\"movie_fps\": %u, \"frames_per_video_frame\": %u, \"frames\": [",
                             s.shutter.samples, s.shutter.sub_steps, s.shutter_angle,
                             s.shutter.sharp, shutter::accumulates(s.plate) ? "true" : "false",
                             shutter::profile_name(s.shutter.profile),
                             s.shutter.centered ? "true" : "false",
                             s.shutter_uses_linear() ? "scene_linear" : "display_sdr",
                             odt_hlsl::odt_mode_name(s.odt_mode),
                             s.shutter_float32 ? "true" : "false",
                             !s.audio_partial && s.audio_trace.size() == frames && frames ? "true"
                                                                                           : "false",
                             s.fps * s.shutter.sub_steps, s.shutter.sub_steps);
            else
                std::fprintf(file,
                             "\n  ],\n  \"movie_audio\": {\"version\": 1, \"complete\": %s, \"frames\": [",
                             !s.audio_partial && s.audio_trace.size() == frames && frames ? "true" : "false");
            for (std::size_t i = 0; i < s.audio_trace.size(); ++i) {
                const auto& a = s.audio_trace[i];
                std::fprintf(file, "%s\n    [%llu, %llu, %llu, %llu, %u]", i ? "," : "",
                             static_cast<unsigned long long>(a.take),
                             static_cast<unsigned long long>(a.first),
                             static_cast<unsigned long long>(a.end),
                             static_cast<unsigned long long>(a.movie_frame), a.rate);
            }
            std::fprintf(file, "\n  ]}\n}\n");
        });
    } catch (...) {
        return false;
    }
}
bool write_camera_sidecar(const Session& s) noexcept {
    if (!s.camera_enabled)
        return true;
    try {
        const auto destination = s.camera_only ? s.path : s.path + L".camera-track.json";
        return publish_sidecar(s, destination, [&](std::FILE* file) {
            const auto count = s.written.load(std::memory_order_acquire);
            const bool complete = !s.camera_partial && count > 0 && s.camera_trace.size() == count &&
                                  (!s.camera_only || count == s.max_frames);
            const char* reason = s.camera_partial ? s.camera_partial : "missing camera frames";
            std::fprintf(
                file,
                "{\n  \"format\": \"deadlock-dolly-camera-track\",\n  \"version\": 2,\n"
                "  \"fps\": %u,\n  \"fixed_step\": %s,\n  \"frames_written\": %llu,\n"
                "  \"first_qpc\": %llu,\n  \"qpc_frequency\": %llu,\n"
                "  \"width\": %u,\n  \"height\": %u,\n  \"depth\": %s,\n"
                "  \"complete\": %s,\n  \"partial_reason\": \"%s\",\n"
                "  \"source\": \"native-view-hook\",\n"
                "  \"fields\": [\"frame\", \"video_time\", \"phase\", \"x\", \"y\", \"z\", "
                "\"pitch\", \"yaw\", \"roll\", \"horizontal_fov\", \"capture_time\"],\n  \"frames\": [",
                s.fps, s.fixed_step ? "true" : "false", static_cast<unsigned long long>(count),
                static_cast<unsigned long long>(s.first_qpc.load()),
                static_cast<unsigned long long>(s.frequency), s.width, s.height,
                s.depth_enabled ? "true" : "false", complete ? "true" : "false",
                complete ? "" : reason);
            for (std::size_t i = 0; i < s.camera_trace.size(); ++i) {
                const auto& f = s.camera_trace[i];
                const auto& c = f.camera;
                std::fprintf(
                    file,
                    "%s\n    [%llu, %.9f, %.9f, %.17g, %.17g, %.17g, %.17g, %.17g, %.17g, %.17g, %.9f]",
                    i ? "," : "", static_cast<unsigned long long>(f.frame), f.video_time, f.phase,
                    c.position[0], c.position[1], c.position[2], c.angles[0], c.angles[1], c.angles[2],
                    c.horizontal_fov, f.capture_time);
            }
            std::fprintf(file, "\n  ]\n}\n");
        });
    } catch (...) {
        return false;
    }
}

HRESULT media_type(IMFMediaType* type, const GUID& subtype, const Session& s) {
    HRESULT hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_SUBTYPE, subtype);
    if (SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(hr))
        hr = MFSetAttributeSize(type, MF_MT_FRAME_SIZE, s.width, s.height);
    if (SUCCEEDED(hr))
        hr = MFSetAttributeRatio(type, MF_MT_FRAME_RATE, s.fps, 1);
    if (SUCCEEDED(hr))
        hr = MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    if (SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    if (SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    if (SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    return hr;
}

HRESULT try_open_writer(MediaApi& api, const Session& s, IMFByteStream* file, BOOL hardware,
                        UINT32 profile, Com<IMFSinkWriter>& writer, DWORD& stream) {
    writer.reset();
    stream = 0;
    Com<IMFAttributes> attributes;
    HRESULT hr = api.MFCreateAttributes(attributes.put(), 2);
    if (SUCCEEDED(hr))
        hr = attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    if (SUCCEEDED(hr))
        hr = attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware);
    if (SUCCEEDED(hr))
        hr = api.MFCreateSinkWriterFromURL(nullptr, file, attributes.p, writer.put());
    Com<IMFMediaType> output, input;
    if (SUCCEEDED(hr))
        hr = api.MFCreateMediaType(output.put());
    if (SUCCEEDED(hr))
        hr = media_type(output.p, MFVideoFormat_H264, s);
    if (SUCCEEDED(hr))
        hr = output->SetUINT32(MF_MT_AVG_BITRATE, s.bitrate);
    if (SUCCEEDED(hr) && profile != 0)
        hr = output->SetUINT32(MF_MT_MPEG2_PROFILE, profile);
    if (SUCCEEDED(hr))
        hr = writer->AddStream(output.p, &stream);
    if (SUCCEEDED(hr))
        hr = api.MFCreateMediaType(input.put());
    if (SUCCEEDED(hr))
        hr = media_type(input.p, MFVideoFormat_NV12, s);
    if (SUCCEEDED(hr))
        hr = input->SetUINT32(MF_MT_DEFAULT_STRIDE, s.width);
    if (SUCCEEDED(hr))
        hr = writer->SetInputMediaType(stream, input.p, nullptr);
    if (SUCCEEDED(hr))
        hr = writer->BeginWriting();
    if (FAILED(hr))
        writer.reset();
    return hr;
}

HRESULT begin_writer(MediaApi& api, Session& s, Com<IMFByteStream>& file,
                     Com<IMFSinkWriter>& writer, DWORD& stream, bool& created) {
    if (GetFileAttributesW(s.path.c_str()) != INVALID_FILE_ATTRIBUTES)
        return HRESULT_FROM_WIN32(ERROR_FILE_EXISTS);
    struct Attempt {
        BOOL hardware;
        UINT32 profile;
    };
    constexpr Attempt kAttempts[] = {
        {TRUE, eAVEncH264VProfile_Main},
        {TRUE, 0},
        {FALSE, eAVEncH264VProfile_Main},
        {FALSE, eAVEncH264VProfile_Base},
        {FALSE, 0},
    };
    HRESULT first_err = E_FAIL;
    for (std::size_t i = 0; i < std::size(kAttempts); ++i) {
        const MF_FILE_OPENMODE mode =
            i == 0 ? MF_OPENMODE_FAIL_IF_EXIST : MF_OPENMODE_DELETE_IF_EXIST;
        HRESULT hr = api.MFCreateFile(MF_ACCESSMODE_WRITE, mode, MF_FILEFLAGS_NONE,
                                      s.staging.c_str(), file.put());
        if (FAILED(hr))
            return i == 0 ? hr : first_err;
        created = true;
        hr = try_open_writer(api, s, file.p, kAttempts[i].hardware, kAttempts[i].profile, writer,
                             stream);
        if (SUCCEEDED(hr))
            return S_OK;
        file.reset();
        if (first_err == E_FAIL)
            first_err = hr;
    }
    return first_err;
}

HRESULT make_sample(MediaApi& api, const Session& s, const CpuFrame& frame,
                    Com<IMFSample>& sample) {
    const DWORD bytes = s.width * s.height * 3 / 2;
    Com<IMFMediaBuffer> buffer;
    HRESULT hr = api.MFCreateMemoryBuffer(bytes, buffer.put());
    BYTE* destination = nullptr;
    if (SUCCEEDED(hr))
        hr = buffer->Lock(&destination, nullptr, nullptr);
    if (SUCCEEDED(hr)) {
        rgb_to_nv12(frame.pixels.data(), std::size_t(s.width) * 4, destination, s.width, s.height,
                    s.rgba);
        hr = buffer->Unlock();
    }
    if (SUCCEEDED(hr))
        hr = buffer->SetCurrentLength(bytes);
    if (SUCCEEDED(hr))
        hr = api.MFCreateSample(sample.put());
    if (SUCCEEDED(hr))
        hr = sample->AddBuffer(buffer.p);
    if (SUCCEEDED(hr))
        hr = sample->SetSampleTime(LONGLONG(frame.pts));
    return hr;
}
void observe_written_frame(Session& s, const FrameStamp& stamp, double video_time) noexcept {
    const auto index = s.written.fetch_add(1, std::memory_order_relaxed);
    s.shot.observe(index, stamp.phase);
    s.shot_clock.observe(index, stamp.phase, stamp.native);
    if (s.fixed_step && !s.audio_partial) {
        if (!stamp.audio.take || stamp.audio.end <= stamp.audio.first)
            s.audio_partial = "missing movie PCM sample";
        else if (s.audio_trace.size() >= kCameraFrameLimit)
            s.audio_partial = "movie audio frame limit reached";
        else {
            try {
                s.audio_trace.push_back(stamp.audio);
            } catch (...) {
                s.audio_partial = "movie audio allocation failed";
            }
        }
    }
    if (s.camera_enabled && !s.camera_partial) {
        bool valid = stamp.has_camera && std::isfinite(stamp.phase) && stamp.phase >= 0 &&
                     std::isfinite(video_time) && video_time >= 0 &&
                     std::isfinite(stamp.camera.horizontal_fov) &&
                     stamp.camera.horizontal_fov > 1 && stamp.camera.horizontal_fov < 179;
        for (unsigned i = 0; i < 3; ++i)
            valid = valid && std::isfinite(stamp.camera.position[i]) &&
                    std::isfinite(stamp.camera.angles[i]);
        if (!valid)
            s.camera_partial = "missing or invalid camera sample";
        else if (s.camera_trace.size() >= kCameraFrameLimit)
            s.camera_partial = "camera frame limit reached";
        else {
            try {
                s.camera_trace.push_back(
                    {index, video_time, stamp.phase, stamp.camera, stamp.capture_time});
            } catch (...) {
                s.camera_partial = "camera allocation failed";
            }
        }
    }
}
HRESULT write_sample(Session& s, IMFSinkWriter* writer, DWORD stream, IMFSample* sample,
                     std::uint64_t start_pts, std::uint64_t end_pts, const FrameStamp& stamp) {
    const auto duration = std::max<std::uint64_t>(1, end_pts > start_pts ? end_pts - start_pts : 1);
    HRESULT hr = sample->SetSampleDuration(LONGLONG(duration));
    if (SUCCEEDED(hr))
        hr = writer->WriteSample(stream, sample);
    if (SUCCEEDED(hr)) {
        observe_written_frame(s, stamp, double(start_pts) / 10000000.0);
        s.duration.store(start_pts + duration, std::memory_order_release);
    }
    return hr;
}
std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), n, nullptr, nullptr);
    return out;
}

exr::Compression aov_exr_compression(std::uint32_t code) noexcept {
    switch (code) {
        case aov::kCompressionNone: return exr::Compression::None;
        case aov::kCompressionZip: return exr::Compression::Zip;
        case aov::kCompressionZips: return exr::Compression::Zips;
        case aov::kCompressionPiz: return exr::Compression::Piz;
        default: return exr::Compression::Zip;
    }
}

const char* aov_compression_name(std::uint32_t code) noexcept {
    switch (code) {
        case aov::kCompressionNone: return "none";
        case aov::kCompressionZip: return "zip";
        case aov::kCompressionZips: return "zips";
        case aov::kCompressionPiz: return "piz";
        default: return "zip";
    }
}

bool write_aov_exr_frame(Session& s, const CpuFrame& frame) noexcept {
    if (!s.aov_needs_hdr_tap()) return true;
    try {
        if (frame.hdr.rgba16f.empty() || frame.hdr.width == 0 || frame.hdr.height == 0) {
            s.aov_failed.fetch_add(1, std::memory_order_relaxed);
            gAovExrFailed.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (!s.aov_dir_ready) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(s.aov_dir), ec);
            if (ec) {
                s.aov_failed.fetch_add(1, std::memory_order_relaxed);
                gAovExrFailed.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            s.aov_dir_ready = true;
        }
        const std::uint64_t idx = s.aov_written.load(std::memory_order_relaxed) + 1;
        wchar_t fname[64]{};
        std::swprintf(fname, 64, L"frame_%06llu.exr", static_cast<unsigned long long>(idx));
        const std::wstring full_w = s.aov_dir + L"\\" + fname;
        const std::string full_utf8 = wide_to_utf8(full_w);

        const std::uint32_t w = frame.hdr.width;
        const std::uint32_t h = frame.hdr.height;
        const bool decode_normal =
            (s.aov_mask & aov::kMaskNormalWs) != 0 && (s.aov_flags & aov::kFlagDecodeNormalWs) != 0;
        const char* tap_name = (frame.hdr.tap_point == hdr_tap::TapPoint::TapB) ? "tap_b" : "tap_a";
        const char* aov_kind = (s.aov_mask & aov::kMaskNormalWs)   ? "normal_ws"
                             : (s.aov_mask & aov::kMaskEmission)   ? "emission"
                             : (s.aov_mask & aov::kMaskShadows)    ? "unshadowed"
                                                                   : "beauty";

        std::vector<std::pair<std::string, std::string>> str_attrs = {
            {"dollyAovKind", aov_kind},
            {"dollyTapPoint", tap_name},
        };
        if (!decode_normal) {
            str_attrs.emplace_back("dollyColorSpace", "lin_rec709");
        }
        std::vector<std::pair<std::string, float>> flt_attrs = {
            {"dollyMaxLuminance", frame.hdr.proof.max_luminance},
            {"dollyFractionGtOne", frame.hdr.proof.fraction_gt_one},
        };
        if (s.aov_exposure_scale > 0.0f) {
            flt_attrs.emplace_back("dollyExposureScale", s.aov_exposure_scale);
        }

        const auto comp = aov_exr_compression(s.aov_compression);
        std::string err;
        bool ok = false;

        if (decode_normal) {
            // Decode [0,1] normal buffer to signed [-1,1] world-space normals and
            // mask sky pixels to (0,0,0) when paired linearized depth is available.
            const std::size_t npix = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
            s.norm_xyz_scratch.resize(npix * 3u);
            auto& norm_xyz = s.norm_xyz_scratch;
            const float* lin_depth = (s.depth_enabled && s.depth_output.linear_count() == npix)
                                         ? s.depth_output.linear_data()
                                         : nullptr;
            for (std::size_t i = 0; i < npix; ++i) {
                const bool is_sky = lin_depth && !std::isfinite(lin_depth[i]);
                if (is_sky) {
                    norm_xyz[i * 3 + 0] = 0;
                    norm_xyz[i * 3 + 1] = 0;
                    norm_xyz[i * 3 + 2] = 0;
                    continue;
                }
                const float r0 = exr::half_to_float(frame.hdr.rgba16f[i * 4 + 0]);
                const float g0 = exr::half_to_float(frame.hdr.rgba16f[i * 4 + 1]);
                const float b0 = exr::half_to_float(frame.hdr.rgba16f[i * 4 + 2]);
                if (!std::isfinite(r0) || !std::isfinite(g0) || !std::isfinite(b0) ||
                    (r0 <= 1e-4f && g0 <= 1e-4f && b0 <= 1e-4f)) {
                    norm_xyz[i * 3 + 0] = 0;
                    norm_xyz[i * 3 + 1] = 0;
                    norm_xyz[i * 3 + 2] = 0;
                    continue;
                }
                const float nx = r0 * 2.0f - 1.0f;
                const float ny = g0 * 2.0f - 1.0f;
                const float nz = b0 * 2.0f - 1.0f;
                const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (len > 1e-4f && std::isfinite(len)) {
                    norm_xyz[i * 3 + 0] = exr::float_to_half(nx / len);
                    norm_xyz[i * 3 + 1] = exr::float_to_half(ny / len);
                    norm_xyz[i * 3 + 2] = exr::float_to_half(nz / len);
                } else {
                    norm_xyz[i * 3 + 0] = 0;
                    norm_xyz[i * 3 + 1] = 0;
                    norm_xyz[i * 3 + 2] = 0;
                }
            }
            exr::PartSpec part;
            part.name = "normal";
            part.width = w;
            part.height = h;
            part.compression = comp;
            part.string_attrs = str_attrs;
            part.float_attrs = flt_attrs;
            part.write_rec709_chromaticities = false;
            const auto* nbytes = reinterpret_cast<const std::uint8_t*>(norm_xyz.data());
            const std::size_t row_bytes = static_cast<std::size_t>(w) * 6u;
            part.channels = {
                {"normal.X", exr::PixelType::Half, nbytes + 0, 6, row_bytes, true},
                {"normal.Y", exr::PixelType::Half, nbytes + 2, 6, row_bytes, true},
                {"normal.Z", exr::PixelType::Half, nbytes + 4, 6, row_bytes, true},
            };
            ok = exr::write_exr_file(full_utf8, {part}, &err);
        } else if ((s.aov_mask & aov::kMaskMultiPart) != 0 &&
                   (s.aov_mask & aov::kMaskDepthExrZip) != 0 && s.depth_enabled &&
                   s.depth_output.linear_count() == static_cast<std::size_t>(w) * h) {
            exr::PartSpec p_color;
            p_color.name = aov_kind;
            p_color.width = w;
            p_color.height = h;
            p_color.compression = comp;
            p_color.string_attrs = str_attrs;
            p_color.float_attrs = flt_attrs;
            p_color.write_rec709_chromaticities = true;
            const auto* cbytes = reinterpret_cast<const std::uint8_t*>(frame.hdr.rgba16f.data());
            const std::size_t crow = static_cast<std::size_t>(w) * 8u;
            p_color.channels = {
                {"B", exr::PixelType::Half, cbytes + 4, 8, crow, false},
                {"G", exr::PixelType::Half, cbytes + 2, 8, crow, false},
                {"R", exr::PixelType::Half, cbytes + 0, 8, crow, false},
            };
            exr::PartSpec p_depth;
            p_depth.name = "depth";
            p_depth.width = w;
            p_depth.height = h;
            p_depth.compression = comp;
            p_depth.write_rec709_chromaticities = false;
            p_depth.channels = {
                {"Z", exr::PixelType::Float, s.depth_output.linear_data(), 4,
                 static_cast<std::size_t>(w) * 4u, true},
            };
            ok = exr::write_exr_file(full_utf8, {p_color, p_depth}, &err);
        } else {
            ok = exr::write_rgba16f_exr(
                full_utf8, w, h, frame.hdr.rgba16f.data(), static_cast<std::size_t>(w) * 8u,
                false, comp, str_attrs, flt_attrs, &err);
        }

        if (!ok) {
            s.aov_failed.fetch_add(1, std::memory_order_relaxed);
            gAovExrFailed.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        s.aov_written.store(idx, std::memory_order_release);
        gAovExrWritten.fetch_add(1, std::memory_order_relaxed);
        s.aov_width = w;
        s.aov_height = h;
        s.aov_last_tap = static_cast<std::uint32_t>(frame.hdr.tap_point);
        if (frame.hdr.proof.max_luminance > s.aov_max_lum)
            s.aov_max_lum = frame.hdr.proof.max_luminance;
        if (frame.hdr.proof.fraction_gt_one > s.aov_max_frac_gt1)
            s.aov_max_frac_gt1 = frame.hdr.proof.fraction_gt_one;
        if (frame.hdr.proof.proven_hdr)
            s.aov_proven_hdr = true;
        return true;
    } catch (...) {
        s.aov_failed.fetch_add(1, std::memory_order_relaxed);
        gAovExrFailed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
}

bool write_crypto_exr_frame(Session& s, const CpuFrame& frame) noexcept {
    if (!s.aov_needs_crypto()) return true;
    try {
        if (frame.crypto.overflow || !frame.crypto.valid()) {
            s.crypto_failed.fetch_add(1, std::memory_order_relaxed);
            gAovExrFailed.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (!s.crypto_dir_ready) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(s.crypto_dir), ec);
            if (ec) {
                s.crypto_failed.fetch_add(1, std::memory_order_relaxed);
                gAovExrFailed.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            s.crypto_dir_ready = true;
        }
        const std::uint64_t idx = s.crypto_written.load(std::memory_order_relaxed) + 1;
        wchar_t fname[64]{};
        std::swprintf(fname, 64, L"frame_%06llu.exr", static_cast<unsigned long long>(idx));
        const std::string full_utf8 = wide_to_utf8(s.crypto_dir + L"\\" + fname);

        const auto comp = aov_exr_compression(s.aov_compression);
        std::vector<exr::PartSpec> parts;
        parts.reserve(frame.crypto.layers.size());
        for (const auto& layer : frame.crypto.layers) {
            exr::PartSpec part;
            const std::string lname = crypto::layer_name(layer.kind);
            part.name = lname;
            part.width = layer.width;
            part.height = layer.height;
            part.compression = comp;
            part.write_rec709_chromaticities = false;
            part.string_attrs = layer.metadata;
            part.string_attrs.emplace_back("dollyAovKind", "cryptomatte");
            part.string_attrs.emplace_back("dollyColorSpace", "data_linear");

            const std::size_t row_bytes = static_cast<std::size_t>(layer.width) * 16u;
            const char* suffixes[3] = {"00", "01", "02"};
            for (std::uint32_t p = 0; p < crypto::kRankPairs; ++p) {
                const auto* base = reinterpret_cast<const std::uint8_t*>(layer.planes[p].data());
                const std::string prefix = lname + suffixes[p];
                part.channels.push_back(
                    {prefix + ".R", exr::PixelType::Float, base + 0, 16u, row_bytes, true});
                part.channels.push_back(
                    {prefix + ".G", exr::PixelType::Float, base + 4, 16u, row_bytes, true});
                part.channels.push_back(
                    {prefix + ".B", exr::PixelType::Float, base + 8, 16u, row_bytes, true});
                part.channels.push_back(
                    {prefix + ".A", exr::PixelType::Float, base + 12, 16u, row_bytes, true});
            }
            parts.push_back(std::move(part));
        }

        std::string err;
        if (!exr::write_exr_file(full_utf8, parts, &err)) {
            s.crypto_failed.fetch_add(1, std::memory_order_relaxed);
            gAovExrFailed.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        s.crypto_written.store(idx, std::memory_order_release);
        gAovExrWritten.fetch_add(1, std::memory_order_relaxed);
        s.crypto_width = frame.crypto.width;
        s.crypto_height = frame.crypto.height;
        if (frame.crypto.unique_ids > s.crypto_max_ids)
            s.crypto_max_ids = frame.crypto.unique_ids;
        return true;
    } catch (...) {
        s.crypto_failed.fetch_add(1, std::memory_order_relaxed);
        gAovExrFailed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
}

void cleanup_partial_crypto_exrs(const Session& s) noexcept {
    if (!s.aov_needs_crypto() || s.crypto_dir.empty())
        return;
    const std::uint64_t n = s.crypto_written.load(std::memory_order_relaxed);
    for (std::uint64_t i = 1; i <= n; ++i) {
        wchar_t fname[64]{};
        std::swprintf(fname, 64, L"frame_%06llu.exr", static_cast<unsigned long long>(i));
        DeleteFileW((s.crypto_dir + L"\\" + fname).c_str());
    }
}

void cleanup_partial_hdr_exrs(const Session& s) noexcept {
    if (!s.aov_needs_hdr_tap() || s.aov_dir.empty())
        return;
    const std::uint64_t n = s.aov_written.load(std::memory_order_relaxed);
    for (std::uint64_t i = 1; i <= n; ++i) {
        wchar_t fname[64]{};
        std::swprintf(fname, 64, L"frame_%06llu.exr", static_cast<unsigned long long>(i));
        DeleteFileW((s.aov_dir + L"\\" + fname).c_str());
    }
}

bool write_manifest_file(const std::wstring& destination, const char* content) noexcept {
    std::wstring tmp;
    bool created = false;
    try {
        tmp = destination + L".tmp";
        std::FILE* file = nullptr;
        if (_wfopen_s(&file, tmp.c_str(), L"wb") != 0 || !file)
            return false;
        created = true;
        const std::size_t len = std::strlen(content);
        const bool wrote = len == 0 || std::fwrite(content, 1, len, file) == len;
        const bool flushed =
            wrote && std::fflush(file) == 0 && std::ferror(file) == 0 && _commit(_fileno(file)) == 0;
        const bool closed = std::fclose(file) == 0;
        const bool moved =
            flushed && closed &&
            MoveFileExW(tmp.c_str(), destination.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        if (!moved)
            DeleteFileW(tmp.c_str());
        return moved;
    } catch (...) {
        if (created)
            DeleteFileW(tmp.c_str());
        return false;
    }
}

bool write_aov_manifest(const Session& s, bool* wrote_crypto = nullptr,
                        bool* wrote_hdr = nullptr) noexcept {
    if (wrote_crypto)
        *wrote_crypto = false;
    if (wrote_hdr)
        *wrote_hdr = false;
    if (s.aov_needs_crypto() && !s.crypto_dir.empty() && s.crypto_written.load() > 0) {
        try {
            const std::wstring manifest_w = s.crypto_dir + L"\\aov_manifest.json";
            char buf[768]{};
            const int n = std::snprintf(
                buf, sizeof(buf),
                "{\n"
                "  \"schema\": 1,\n"
                "  \"pass\": \"cryptomatte\",\n"
                "  \"spec\": \"Cryptomatte v1.2.0\",\n"
                "  \"frames\": %llu,\n"
                "  \"width\": %u,\n"
                "  \"height\": %u,\n"
                "  \"aov_mask\": %u,\n"
                "  \"ranks\": 6,\n"
                "  \"max_unique_ids\": %u,\n"
                "  \"compression\": \"%s\",\n"
                "  \"pixel_type\": \"float32\"\n"
                "}\n",
                static_cast<unsigned long long>(s.crypto_written.load()), s.crypto_width,
                s.crypto_height, s.aov_mask & aov::kMaskCryptoAny, s.crypto_max_ids,
                aov_compression_name(s.aov_compression));
            if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(buf) ||
                !write_manifest_file(manifest_w, buf))
                return false;
            if (wrote_crypto)
                *wrote_crypto = true;
        } catch (...) {
            return false;
        }
    }
    if (!s.aov_needs_hdr_tap() || s.aov_dir.empty() || s.aov_written.load() == 0)
        return true;
    try {
        const std::wstring manifest_w = s.aov_dir + L"\\aov_manifest.json";
        const char* tap_str = (s.aov_last_tap == static_cast<std::uint32_t>(hdr_tap::TapPoint::TapB))
                                  ? "tap_b"
                                  : "tap_a";
        char buf[1024]{};
        const int n = std::snprintf(
            buf, sizeof(buf),
            "{\n"
            "  \"schema\": 1,\n"
            "  \"frames\": %llu,\n"
            "  \"width\": %u,\n"
            "  \"height\": %u,\n"
            "  \"aov_mask\": %u,\n"
            "  \"compression\": \"%s\",\n"
            "  \"color_space\": \"lin_rec709\",\n"
            "  \"tap_point\": \"%s\",\n"
            "  \"proven_hdr\": %s,\n"
            "  \"max_luminance\": %.6f,\n"
            "  \"max_fraction_gt_one\": %.6f,\n"
            "  \"exposure_scale\": %.6f\n"
            "}\n",
            static_cast<unsigned long long>(s.aov_written.load()), s.aov_width, s.aov_height,
            s.aov_mask, aov_compression_name(s.aov_compression), tap_str,
            s.aov_proven_hdr ? "true" : "false", double(s.aov_max_lum), double(s.aov_max_frac_gt1),
            double(s.aov_exposure_scale));
        if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(buf) ||
            !write_manifest_file(manifest_w, buf))
            return false;
        if (wrote_hdr)
            *wrote_hdr = true;
    } catch (...) {
        return false;
    }
    return true;
}

HRESULT consume_frame(MediaApi& api, Session& s, IMFSinkWriter* writer, DWORD stream,
                      Com<IMFSample>& previous, std::uint64_t& previous_pts,
                      FrameStamp& previous_stamp) {
    const auto read = s.consumed.load(std::memory_order_relaxed);
    auto& frame = s.cpu[read % kSlots];
    Com<IMFSample> next;
    HRESULT hr = make_sample(api, s, frame, next);
    if (SUCCEEDED(hr) && s.depth_enabled && !s.depth_output.write(frame.depth, frame.pts)) {
        hr = s.depth_output.error();
        fail(s, hr, L"Depth frame could not be written; paired recording stopped.");
    }
    if (SUCCEEDED(hr) && s.aov_needs_hdr_tap() && !write_aov_exr_frame(s, frame)) {
        hr = E_FAIL;
        fail(s, hr, L"Scene-linear HDR EXR frame could not be written; recording stopped.");
    }
    if (SUCCEEDED(hr) && s.aov_needs_crypto() && !write_crypto_exr_frame(s, frame)) {
        hr = E_FAIL;
        fail(s, hr,
             frame.crypto.overflow
                 ? L"Cryptomatte ID limit (65,536) exceeded; recording stopped fail-closed."
                 : L"Cryptomatte EXR frame could not be written; recording stopped.");
    }
    const auto pts = frame.pts;
    const auto stamp = frame.stamp;
    s.consumed.store(read + 1, std::memory_order_release);
    notify_all_locked(s);
    if (SUCCEEDED(hr) && previous.p)
        hr = write_sample(s, writer, stream, previous.p, previous_pts, pts, previous_stamp);
    if (FAILED(hr))
        return hr;
    previous.reset();
    previous.p = next.p;
    next.p = nullptr;
    previous_pts = pts;
    previous_stamp = stamp;
    return S_OK;
}
void fail_text(Session& s, HRESULT hr, const std::wstring& message) noexcept {
    publish_error(s, hr, message.c_str(), message.size());
}
std::wstring capture_diagnostic(const Session& s) {
    wchar_t text[448]{};
    std::swprintf(
        text, 448,
        L"capture attempts=%llu no-lock=%llu calls=%llu not-ready=%llu preplay=%llu "
        L"scene-skip=%llu submitted=%llu dropped=%llu produced=%llu",
        static_cast<unsigned long long>(gCaptureAttempts.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(gCaptureNoLock.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(s.capture_calls.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(s.capture_not_ready.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(s.capture_preplay.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(s.capture_scene_skips.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(s.capture_submitted.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(s.capture_dropped.load(std::memory_order_relaxed)),
        static_cast<unsigned long long>(s.capture_produced.load(std::memory_order_relaxed)));
    return text;
}
std::wstring narrow_to_wide(const char* text) {
    if (!text || !*text)
        return L"";
    const int wide = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (wide <= 1)
        return L"";
    std::wstring converted(static_cast<std::size_t>(wide), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, converted.data(), wide) != wide)
        return L"";
    converted.resize(static_cast<std::size_t>(wide) - 1);
    return converted;
}
std::wstring zero_frame_message(const Session& s) {
    const auto skips = s.capture_scene_skips.load(std::memory_order_relaxed);
    if (s.depth_enabled && skips) {
        wchar_t lead[192]{};
        std::swprintf(
            lead, 192,
            L"No depth frame could be verified after %llu rendered frames, so the take was "
            L"discarded. ",
            static_cast<unsigned long long>(skips));
        return std::wstring(lead) + narrow_to_wide(depth::scene_diagnostic());
    }
    return L"Recording ended before any game frame was captured. (" + capture_diagnostic(s) + L")";
}
const wchar_t* codec_token(Codec codec) noexcept {
    switch (codec) {
    case Codec::h264_nvenc:
        return L"h264_nvenc";
    case Codec::hevc_nvenc:
        return L"hevc_nvenc";
    case Codec::h264_mf:
        return L"h264_mf";
    case Codec::libx264:
        return L"libx264";
    case Codec::libx265:
        return L"libx265";
    case Codec::h264_qsv:
        return L"h264_qsv";
    case Codec::hevc_qsv:
        return L"hevc_qsv";
    case Codec::h264_amf:
        return L"h264_amf";
    case Codec::hevc_amf:
        return L"hevc_amf";
    case Codec::lossless:
        return L"ffv1";
    default:
        return L"h264_nvenc";
    }
}
std::uint32_t default_quality(Codec codec) noexcept {
    switch (codec) {
    case Codec::h264_mf:
    case Codec::lossless:
        return 0;
    default:
        return 20;
    }
}
std::wstring preset_token(Codec codec, std::uint32_t index) {
    if (!index)
        index = 5;
    switch (codec) {
    case Codec::h264_nvenc:
    case Codec::hevc_nvenc:
        return L"p" + std::to_wstring(std::min<std::uint32_t>(index, 7));
    case Codec::libx264:
    case Codec::libx265: {
        static const wchar_t* names[] = {L"ultrafast", L"superfast", L"veryfast", L"faster",
                                         L"fast",      L"medium",    L"slow"};
        return names[std::min<std::uint32_t>(index, 7) - 1];
    }
    default:
        return L"";
    }
}
std::wstring quote_arg(const std::wstring& value) {
    std::wstring out;
    out.reserve(value.size() + 2);
    out.push_back(L'"');
    for (wchar_t c : value) {
        if (c == L'"')
            out.push_back(L'\\');
        out.push_back(c);
    }
    out.push_back(L'"');
    return out;
}
std::wstring build_ffmpeg_command(const Session& s) {
    const bool mp4 =
        s.path.size() >= 4 && _wcsicmp(s.path.c_str() + s.path.size() - 4, L".mp4") == 0;
    const bool mov =
        s.path.size() >= 4 && _wcsicmp(s.path.c_str() + s.path.size() - 4, L".mov") == 0;
    const Codec codec = s.codec == Codec::auto_select ? Codec::h264_nvenc : s.codec;
    std::wstring cmd = quote_arg(s.ffmpeg);
    cmd += L" -hide_banner -loglevel error -nostdin -n";
    cmd += L" -f rawvideo -pixel_format ";
    cmd += s.rgba ? L"rgba" : L"bgra";
    cmd += L" -video_size " + std::to_wstring(s.width) + L"x" + std::to_wstring(s.height);
    cmd += L" -framerate " + std::to_wstring(s.fps);
    cmd += L" -i pipe:0 -an -c:v ";
    cmd += codec_token(codec);
    const auto preset = preset_token(codec, s.preset);
    if (!preset.empty())
        cmd += L" -preset " + preset;
    const auto quality = s.quality ? s.quality : default_quality(codec);
    switch (codec) {
    case Codec::h264_nvenc:
    case Codec::hevc_nvenc:
        cmd += L" -rc vbr -cq " + std::to_wstring(quality) + L" -b:v 0";
        break;
    case Codec::libx264:
    case Codec::libx265:
        cmd += L" -crf " + std::to_wstring(quality) + L" -b:v 0";
        break;
    case Codec::h264_qsv:
    case Codec::hevc_qsv:
        cmd += L" -global_quality " + std::to_wstring(quality);
        break;
    case Codec::h264_amf:
    case Codec::hevc_amf:
        cmd +=
            L" -rc cqp -qp_i " + std::to_wstring(quality) + L" -qp_p " + std::to_wstring(quality);
        break;
    case Codec::lossless:
        cmd += L" -pix_fmt bgra";
        break;
    default:
        cmd += L" -b:v " + std::to_wstring(s.bitrate);
        break;
    }
    if (codec != Codec::lossless) {
        cmd += L" -vf scale=out_color_matrix=bt709:out_range=tv,"
               L"setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709"
               L" -pix_fmt yuv420p -colorspace bt709 -color_primaries bt709"
               L" -color_trc bt709 -color_range tv";
    }
    if (mov && codec == Codec::h264_mf) {
        // The MF H.264 encoder can omit the range flag, and QuickTime MOV
        // does not otherwise preserve it. Signal the actual limited range in
        // the H.264 stream itself so editors do not have to guess.
        cmd += L" -bsf:v h264_metadata=video_full_range_flag=0";
    }
    if (mp4)
        cmd += L" -movflags +faststart";
    cmd += L" ";
    cmd += quote_arg(s.staging);
    return cmd;
}
std::wstring build_depth_command(const Session& s, std::uint32_t width, std::uint32_t height) {
    std::wstring cmd = quote_arg(s.ffmpeg);
    cmd += L" -hide_banner -loglevel error -nostdin -n";
    cmd += L" -f rawvideo -pixel_format gray16le";
    cmd += L" -video_size " + std::to_wstring(width) + L"x" + std::to_wstring(height);
    cmd += L" -framerate " + std::to_wstring(s.fps);
    cmd += L" -i pipe:0 -an -c:v prores_ks -profile:v 4444 -pix_fmt yuv444p10le";
    cmd += L" ";
    cmd += quote_arg(s.depth_video_path);
    return cmd;
}
HRESULT write_all(Session& s, HANDLE pipe, const void* data, std::size_t bytes) noexcept {
    const auto* cursor = static_cast<const unsigned char*>(data);
    while (bytes) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes, 1u << 24));
        if (!WriteFile(pipe, cursor, chunk, &written, nullptr) || !written)
            return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_BROKEN_PIPE);
        s.pipe_writes.fetch_add(1, std::memory_order_release);
        cursor += written;
        bytes -= written;
    }
    return S_OK;
}
class WriteStallGuard {
public:
    explicit WriteStallGuard(Session& s) : s_(s), thread_([this] { run(); }) {}
    ~WriteStallGuard() { close(); }
    WriteStallGuard(const WriteStallGuard&) = delete;
    WriteStallGuard& operator=(const WriteStallGuard&) = delete;
    void close() noexcept {
        {
            std::lock_guard<std::mutex> lock(s_.stall_mutex);
            s_.inputs_closed.store(true, std::memory_order_release);
        }
        s_.stall_wake.notify_all();
        if (thread_.joinable())
            thread_.join();
    }

private:
    void run() noexcept {
        WriteStallWatch watch;
        std::unique_lock<std::mutex> lock(s_.stall_mutex);
        while (!s_.inputs_closed.load(std::memory_order_acquire)) {
            s_.stall_wake.wait_for(lock, std::chrono::milliseconds(100));
            if (s_.inputs_closed.load(std::memory_order_acquire))
                return;
            const bool stopping = s_.stopping.load(std::memory_order_acquire) &&
                                  !s_.cancel.load(std::memory_order_acquire) &&
                                  SUCCEEDED(s_.error.load());
            if (watch.stalled(GetTickCount64(), stopping,
                              s_.pipe_writes.load(std::memory_order_acquire))) {
                fail(s_, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                     L"FFmpeg stopped reading frames and was ended after the recording was "
                     L"stopped.");
                return;
            }
        }
    }
    Session& s_;
    std::thread thread_;
};
std::wstring read_log_error(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return L"";
    LARGE_INTEGER size{};
    std::string data;
    if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20)) {
        data.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD read = 0;
        ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr);
        data.resize(read);
    }
    CloseHandle(file);
    if (data.empty())
        return L"";
    const int wide =
        MultiByteToWideChar(CP_UTF8, 0, data.data(), static_cast<int>(data.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(std::max(0, wide)), L'\0');
    if (wide > 0)
        MultiByteToWideChar(CP_UTF8, 0, data.data(), static_cast<int>(data.size()), out.data(),
                            wide);
    return encoder_error_summary(out);
}
struct Child {
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE input = nullptr;
    std::wstring log;
    void close_input() noexcept {
        if (input) {
            CloseHandle(input);
            input = nullptr;
        }
    }
    void close_process(Session& s) noexcept {
        if (process) {
            {
                std::lock_guard<std::mutex> lock(s.child_mutex);
                s.children.remove(process);
            }
            CloseHandle(process);
            process = nullptr;
        }
        if (job) {
            CloseHandle(job);
            job = nullptr;
        }
    }
};
std::uint64_t child_activity(HANDLE process) noexcept {
    std::uint64_t total = 0;
    IO_COUNTERS io{};
    if (GetProcessIoCounters(process, &io))
        total += io.ReadTransferCount + io.WriteTransferCount + io.OtherTransferCount;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(process, &created, &exited, &kernel, &user))
        total += (std::uint64_t(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) +
                 (std::uint64_t(user.dwHighDateTime) << 32 | user.dwLowDateTime);
    return total;
}
enum class Finish { exited, stalled, cancelled };
Finish wait_for_finish(Session& s, HANDLE process, FinalizeWatch& watch) noexcept {
    while (WaitForSingleObject(process, 250) == WAIT_TIMEOUT) {
        apply_deferred_stop(s);
        if (s.cancel.load(std::memory_order_acquire))
            return Finish::cancelled;
        if (const auto closing = s.closing_at.load(std::memory_order_acquire))
            watch.cap(closing, kShutdownFinalizeMs);
        if (!watch.keep_waiting(GetTickCount64(), child_activity(process)))
            return Finish::stalled;
    }
    apply_deferred_stop(s);
    return s.cancel.load(std::memory_order_acquire) ? Finish::cancelled : Finish::exited;
}
enum class WriteStage { color_pipe, depth_sequence, depth_pipe };
const wchar_t* write_stage_name(WriteStage stage) noexcept {
    switch (stage) {
    case WriteStage::color_pipe:
        return L"the color FFmpeg pipe";
    case WriteStage::depth_sequence:
        return L"the depth sequence writer";
    case WriteStage::depth_pipe:
        return L"the depth FFmpeg pipe";
    }
    return L"the encoder";
}
std::wstring write_failure_detail(WriteStage stage, HRESULT hr, const Child& color,
                                  const Child& depth) {
    std::wstring detail = write_stage_name(stage);
    if (hr == HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE))
        detail += L" closed its input";
    else
        detail += L" failed";
    const Child* failed = stage == WriteStage::color_pipe   ? &color
                          : stage == WriteStage::depth_pipe ? &depth
                                                            : nullptr;
    const auto tail = failed ? read_log_error(failed->log) : std::wstring();
    if (!tail.empty()) {
        detail += L": ";
        detail += tail;
    }
    return detail;
}
bool spawn_encoder(Session& s, Child& child, const std::wstring& command,
                   const std::wstring& output, const wchar_t* label, std::wstring& error) {
    if (GetFileAttributesW(output.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The output file already exists. Choose a new filename.";
        return false;
    }
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE read_end = nullptr, write_end = nullptr;
    constexpr DWORD kEncoderPipeBytes = 16u * 1024u * 1024u;
    if (!CreatePipe(&read_end, &write_end, &sa, kEncoderPipeBytes) &&
        !CreatePipe(&read_end, &write_end, &sa, 0)) {
        error = L"Could not create the FFmpeg input pipe.";
        return false;
    }
    SetHandleInformation(write_end, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    child.log = std::wstring(temp) + L"DollyFFmpeg-" + std::to_wstring(GetCurrentProcessId()) +
                L"-" + label + L"-" + std::to_wstring(GetTickCount64()) + L".log";
    HANDLE log = CreateFileW(child.log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (!nul || nul == INVALID_HANDLE_VALUE || !log || log == INVALID_HANDLE_VALUE) {
        if (nul && nul != INVALID_HANDLE_VALUE)
            CloseHandle(nul);
        if (log && log != INVALID_HANDLE_VALUE)
            CloseHandle(log);
        CloseHandle(read_end);
        CloseHandle(write_end);
        error = L"Could not prepare the FFmpeg output handles.";
        return false;
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = read_end;
    si.hStdOutput = nul;
    si.hStdError = log;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(0);
    const BOOL started =
        CreateProcessW(s.ffmpeg.c_str(), mutable_command.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    CloseHandle(read_end);
    CloseHandle(nul);
    CloseHandle(log);
    if (!started) {
        CloseHandle(write_end);
        error = L"FFmpeg could not start. Check the selected ffmpeg.exe path and codec support.";
        return false;
    }
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
                                    sizeof(limits)) &&
            AssignProcessToJobObject(job, pi.hProcess)) {
            child.job = job;
        } else {
            CloseHandle(job);
        }
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    child.process = pi.hProcess;
    child.input = write_end;
    std::lock_guard<std::mutex> lock(s.child_mutex);
    if (!s.children.add(pi.hProcess, [](HANDLE process) { TerminateProcess(process, 1); }))
        TerminateProcess(pi.hProcess, 1);
    return true;
}
bool spawn_ffmpeg(Session& s, Child& child, std::wstring& error) {
    if (GetFileAttributesW(s.path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        error = L"The output file already exists. Choose a new filename.";
        return false;
    }
    return spawn_encoder(s, child, build_ffmpeg_command(s), s.staging, L"color", error);
}
bool spawn_depth_ffmpeg(Session& s, Child& child, std::uint32_t width, std::uint32_t height,
                        std::wstring& error) {
    return spawn_encoder(s, child, build_depth_command(s, width, height), s.depth_video_path,
                         L"depth", error);
}
void reject_incomplete_take(Session& s, bool& finalized, bool cancelled) noexcept {
    if (!finalized || cancelled || FAILED(s.error.load()) || !s.dropped.load())
        return;
    // Real-time (non-fixed-step) color exports preserve wall-clock timing via
    // Media Foundation PTS or FFmpeg CFR frame-hold, so missed capture slots do
    // not shorten or corrupt the exported MP4 unless paired depth/AOV EXR
    // streams require strict 1:1 frame correspondence.
    if (!s.fixed_step && !s.depth_enabled && !s.aov_needs_any_exr())
        return;
    fail(s, HRESULT_FROM_WIN32(ERROR_INVALID_DATA),
         L"Export lost frames and was discarded to prevent a shortened or incomplete video. "
         L"Use fixed-step export; if already enabled, lower the export FPS or rendering load.");
    finalized = false;
}

void finalize_take_outputs(Session& s, bool created, bool& finalized, bool cancelled,
                           bool keep_unfinished) noexcept {
    reject_incomplete_take(s, finalized, cancelled);
    if (s.depth_enabled && finalized && !cancelled && SUCCEEDED(s.error.load()) &&
        !s.depth_output.finish(s.written.load())) {
        wchar_t message[256]{};
        std::swprintf(
            message, 256,
            L"Depth sequence could not be finalized with the encoded color frame count (color frames %llu, depth skips %llu).",
            static_cast<unsigned long long>(s.written.load()),
            static_cast<unsigned long long>(s.depth_skips.load()));
        fail(s, s.depth_output.error(), message);
        finalized = false;
    }
    bool wrote_shot = false, wrote_camera = false;
    bool wrote_aov_crypto = false, wrote_aov_hdr = false;
    const auto rollback_sidecars = [&]() noexcept {
        try {
            if (wrote_shot)
                DeleteFileW((s.path + L".shot.json").c_str());
            if (wrote_camera)
                DeleteFileW((s.path + L".camera-track.json").c_str());
            if (wrote_aov_hdr)
                DeleteFileW((s.aov_dir + L"\\aov_manifest.json").c_str());
            if (wrote_aov_crypto)
                DeleteFileW((s.crypto_dir + L"\\aov_manifest.json").c_str());
        } catch (...) {
        }
    };
    if (created && finalized && !cancelled && SUCCEEDED(s.error.load())) {
        if (s.shot.open()) {
            if (write_shot_sidecar(s))
                wrote_shot = true;
            else
                fail(s, E_FAIL, L"Shot metadata sidecar (.shot.json) could not be written.");
        }
        if (SUCCEEDED(s.error.load()) && s.camera_enabled) {
            if (write_camera_sidecar(s))
                wrote_camera = true;
            else
                fail(s, E_FAIL, L"Camera track sidecar (.camera-track.json) could not be written.");
        }
        if (SUCCEEDED(s.error.load()) && s.aov_needs_any_exr()) {
            if (!write_aov_manifest(s, &wrote_aov_crypto, &wrote_aov_hdr))
                fail(s, E_FAIL, L"AOV manifest (aov_manifest.json) could not be written.");
        }
        if (FAILED(s.error.load()))
            finalized = false;
    }
    if (!finalized || cancelled || FAILED(s.error.load())) {
        rollback_sidecars();
        if (s.depth_enabled && !keep_unfinished)
            s.depth_output.discard();
        if (created && !keep_unfinished)
            DeleteFileW(s.staging.c_str());
        if (!keep_unfinished) {
            cleanup_partial_hdr_exrs(s);
            cleanup_partial_crypto_exrs(s);
        }
        return;
    }
    if (created) {
        publish_take(s);
        if (SUCCEEDED(s.error.load()))
            remember_capture_rate(s);
        else
            rollback_sidecars();
    }
}

void encode_ffmpeg(std::shared_ptr<Session> s) noexcept {
    bool created = false, finalized = false, wrote_any = false, keep_unfinished = false;
    std::uint64_t frames = 0;
    Child child, depth_child;
    std::vector<std::uint16_t> depth_gray;
    const bool realtime_cfr = !s->fixed_step && !s->depth_enabled && !s->aov_needs_any_exr();
    std::vector<std::uint8_t> last_pixels;
    FrameStamp last_stamp{};
    std::unique_ptr<WriteStallGuard> stall_guard;
    try {
        const auto deadline = GetTickCount64() + 10000;
        while (!s->configured.load(std::memory_order_acquire) &&
               !s->stopping.load(std::memory_order_acquire)) {
            {
                std::unique_lock<std::mutex> lock(s->wait_mutex);
                s->wake.wait_for(lock, std::chrono::milliseconds(20));
            }
            apply_deferred_stop(*s);
            if (GetTickCount64() > deadline)
                fail(*s, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                     L"Recording did not receive a game frame within 10 seconds. Restore the "
                     L"Deadlock window and retry. If it persists, export diagnostics.");
        }
        if (!s->stopping.load()) {
            std::wstring error;
            if (s->ffmpeg.empty() || !spawn_ffmpeg(*s, child, error)) {
                fail_text(*s, HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND),
                          error.empty() ? std::wstring(L"FFmpeg is unavailable.") : error);
            } else {
                created = true;
                stall_guard = std::make_unique<WriteStallGuard>(*s);
                if (s->depth_enabled &&
                    !s->depth_output.begin(s->depth_directory.c_str(), s->depth_exr, true, s->width,
                                           s->height))
                    fail(
                        *s, s->depth_output.error(),
                        L"Could not create a new depth layer folder. Existing folders are never overwritten.");
                for (auto& frame : s->cpu)
                    frame.pixels.resize(std::size_t(s->width) * s->height * 4);
                if (SUCCEEDED(s->error.load())) {
                    set_state(*s, State::recording);
                    s->ready.store(true, std::memory_order_release);
                }
            }
        }
        WriteStage write_stage = WriteStage::color_pipe;
        const auto write_frame = [&](const CpuFrame& frame) -> HRESULT {
            write_stage = WriteStage::color_pipe;
            HRESULT hr = write_all(*s, child.input, frame.pixels.data(), frame.pixels.size());
            if (FAILED(hr))
                return hr;
            if (s->depth_enabled) {
                write_stage = WriteStage::depth_sequence;
                if (!s->depth_output.write(frame.depth, frame.pts))
                    return s->depth_output.error();
                if (!depth_child.process) {
                    write_stage = WriteStage::depth_pipe;
                    std::wstring error;
                    if (!spawn_depth_ffmpeg(*s, depth_child, frame.depth.frame.width,
                                            frame.depth.frame.height, error)) {
                        fail_text(*s, HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND),
                                  error.empty() ? std::wstring(L"The depth encoder could not start.")
                                                : error);
                        return E_FAIL;
                    }
                }
                if (depth_child.process && depth_child.input) {
                    write_stage = WriteStage::depth_pipe;
                    const auto* linear = s->depth_output.linear_data();
                    const auto count = s->depth_output.linear_count();
                    depth_gray.resize(count);
                    for (std::size_t i = 0; i < count; ++i)
                        depth_gray[i] = depth_gray16(linear[i], kDepthUnitMax);
                    hr = write_all(*s, depth_child.input, depth_gray.data(),
                                   depth_gray.size() * sizeof(std::uint16_t));
                    if (FAILED(hr))
                        return hr;
                }
            }
            if (s->aov_needs_hdr_tap() && !write_aov_exr_frame(*s, frame)) {
                fail(*s, E_FAIL, L"Scene-linear HDR EXR frame could not be written; recording stopped.");
                return E_FAIL;
            }
            if (s->aov_needs_crypto() && !write_crypto_exr_frame(*s, frame)) {
                fail(*s, E_FAIL,
                     frame.crypto.overflow
                         ? L"Cryptomatte ID limit (65,536) exceeded; recording stopped fail-closed."
                         : L"Cryptomatte EXR frame could not be written; recording stopped.");
                return E_FAIL;
            }
            return S_OK;
        };
        const auto write_hold_frames = [&](std::uint32_t count, const wchar_t* color_failed) -> bool {
            if (!count || last_pixels.empty())
                return true;
            write_stage = WriteStage::color_pipe;
            for (std::uint32_t h = 0; h < count; ++h) {
                if (s->cancel.load(std::memory_order_acquire) || FAILED(s->error.load()))
                    return false;
                if (s->max_frames && frames >= s->max_frames)
                    break;
                const HRESULT hr = write_all(*s, child.input, last_pixels.data(), last_pixels.size());
                if (FAILED(hr)) {
                    if (s->cancel.load(std::memory_order_acquire))
                        return false;
                    std::wstring message = color_failed;
                    message += L" (" + write_failure_detail(write_stage, hr, child, depth_child) + L")";
                    fail_text(*s, hr, message);
                    return false;
                }
                wrote_any = true;
                ++frames;
                observe_written_frame(*s, last_stamp,
                                      double(frames - 1) / std::max<std::uint32_t>(1, s->fps));
                s->duration.store(frames * 10000000ull / std::max<std::uint32_t>(1, s->fps),
                                  std::memory_order_release);
            }
            return true;
        };
        const auto write_next = [&](const wchar_t* color_failed,
                                    const wchar_t* paired_failed) -> bool {
            const auto read = s->consumed.load(std::memory_order_relaxed);
            const auto& frame = s->cpu[read % kSlots];
            const auto stamp = frame.stamp;
            const auto pts = frame.pts;
            if (realtime_cfr && !last_pixels.empty()) {
                std::uint32_t hold = realtime_cfr_hold_count(frames, pts, s->fps);
                if (s->max_frames) {
                    const std::uint64_t room =
                        frames + 1 < s->max_frames ? (s->max_frames - frames - 1) : 0ull;
                    hold = static_cast<std::uint32_t>(std::min<std::uint64_t>(hold, room));
                }
                if (hold && !write_hold_frames(hold, color_failed)) {
                    s->consumed.store(read + 1, std::memory_order_release);
                    notify_all_locked(*s);
                    return false;
                }
            }
            const HRESULT hr = write_frame(frame);
            if (SUCCEEDED(hr) && realtime_cfr) {
                last_pixels.assign(frame.pixels.begin(), frame.pixels.end());
                last_stamp = stamp;
            }
            s->consumed.store(read + 1, std::memory_order_release);
            notify_all_locked(*s);
            if (FAILED(hr)) {
                if (s->cancel.load(std::memory_order_acquire))
                    return false;
                std::wstring message = s->depth_enabled ? paired_failed : color_failed;
                message += L" (" + write_failure_detail(write_stage, hr, child, depth_child) + L")";
                fail_text(*s, hr, message);
                return false;
            }
            wrote_any = true;
            ++frames;
            observe_written_frame(*s, stamp,
                                  double(frames - 1) / std::max<std::uint32_t>(1, s->fps));
            s->duration.store(frames * 10000000ull / std::max<std::uint32_t>(1, s->fps),
                              std::memory_order_release);
            return true;
        };
        std::uint64_t stop_deadline = 0;
        while (child.process && SUCCEEDED(s->error.load()) && !s->cancel.load()) {
            apply_deferred_stop(*s);
            const bool stopping = s->stopping.load(std::memory_order_acquire);
            if (stopping && !stop_deadline) {
                set_state(*s, State::finalizing);
                stop_deadline = GetTickCount64() + 250;
            }
            if (s->consumed.load(std::memory_order_relaxed) !=
                s->produced.load(std::memory_order_acquire)) {
                if (!write_next(L"FFmpeg stopped accepting frames. Check the encoder and "
                                L"output path.",
                                L"Paired color/depth recording stopped."))
                    break;
                continue;
            }
            if (stopping && (!s->gpu_pending.load(std::memory_order_acquire) ||
                             GetTickCount64() >= stop_deadline))
                break;
            std::unique_lock<std::mutex> lock(s->wait_mutex);
            s->wake.wait_for(lock, std::chrono::milliseconds(5));
        }
        quiesce_producers(*s);
        s->dropped.fetch_add(s->gpu_pending.exchange(0), std::memory_order_relaxed);
        while (child.process && !s->cancel.load() && SUCCEEDED(s->error.load()) &&
               s->consumed.load() != s->produced.load(std::memory_order_acquire)) {
            if (!write_next(L"FFmpeg stopped accepting frames while finishing.",
                            L"Paired color/depth recording failed while finishing."))
                break;
        }
        if (realtime_cfr && child.process && !s->cancel.load() && SUCCEEDED(s->error.load()) &&
            wrote_any && !last_pixels.empty()) {
            const auto first = s->first_qpc.load(std::memory_order_acquire);
            const auto last = s->stop_qpc.load(std::memory_order_acquire);
            const auto elapsed =
                last > first ? clock_units(last - first, s->frequency, 10000000ull) : 0ull;
            const auto max_tail = std::min<std::uint32_t>(std::max<std::uint32_t>(1u, s->fps) * 2u, 600u);
            std::uint32_t trailing = realtime_cfr_hold_count(frames, elapsed, s->fps, max_tail);
            if (s->max_frames) {
                const std::uint64_t room = frames < s->max_frames ? (s->max_frames - frames) : 0ull;
                trailing = static_cast<std::uint32_t>(std::min<std::uint64_t>(trailing, room));
            }
            if (trailing)
                write_hold_frames(trailing, L"FFmpeg stopped accepting frames while finishing.");
        }
        if (stall_guard)
            stall_guard->close();
        else
            s->inputs_closed.store(true, std::memory_order_release);
        child.close_input();
        depth_child.close_input();
        FinalizeWatch watch;
        if (child.process && !s->cancel.load() && SUCCEEDED(s->error.load())) {
            if (!wrote_any) {
                fail_text(*s, E_FAIL, zero_frame_message(*s));
            } else {
                watch.begin(GetTickCount64(), child_activity(child.process));
                const Finish finish = wait_for_finish(*s, child.process, watch);
                DWORD code = 1;
                GetExitCodeProcess(child.process, &code);
                if (finish == Finish::stalled) {
                    keep_unfinished = true;
                    fail(*s, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                         L"FFmpeg stopped making progress while finishing the recording. The "
                         L"unfinished file was kept with .partial in its name.");
                } else if (finish == Finish::exited && code != 0) {
                    const auto tail = read_log_error(child.log);
                    fail_text(
                        *s, E_FAIL,
                        tail.empty()
                            ? std::wstring(
                                  L"FFmpeg could not encode the recording. This build may lack the selected encoder.")
                            : tail);
                } else if (finish == Finish::exited) {
                    finalized = true;
                }
            }
        }
        if (finalized && depth_child.process && !s->cancel.load() && SUCCEEDED(s->error.load())) {
            watch.next_child(GetTickCount64(), child_activity(depth_child.process));
            const Finish finish = wait_for_finish(*s, depth_child.process, watch);
            DWORD code = 1;
            GetExitCodeProcess(depth_child.process, &code);
            if (finish == Finish::stalled) {
                keep_unfinished = true;
                fail(*s, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                     L"The depth encoder stopped making progress while finishing. The recorded "
                     L"files were kept, the video with .partial in its name.");
                finalized = false;
            } else if (finish == Finish::exited && code != 0) {
                const auto tail = read_log_error(depth_child.log);
                fail_text(
                    *s, E_FAIL,
                    tail.empty()
                        ? std::wstring(
                              L"The depth master could not be encoded. This FFmpeg build must support ProRes 4444.")
                        : tail);
                finalized = false;
            }
        }
    } catch (...) {
        fail(*s, E_OUTOFMEMORY,
             L"Video recording ran out of memory or the encoder could not continue.");
    }
    stall_guard.reset();
    quiesce_producers(*s);
    const bool cancelled = decide_cancel(*s);
    if (child.process && (cancelled || FAILED(s->error.load()))) {
        TerminateProcess(child.process, 1);
        WaitForSingleObject(child.process, 5000);
    }
    if (depth_child.process && (cancelled || FAILED(s->error.load()))) {
        TerminateProcess(depth_child.process, 1);
        WaitForSingleObject(depth_child.process, 5000);
    }
    child.close_input();
    child.close_process(*s);
    depth_child.close_input();
    depth_child.close_process(*s);
    if (cancelled || FAILED(s->error.load()))
        s->dropped.fetch_add(s->produced.load() - s->consumed.load(), std::memory_order_relaxed);
    if (!child.log.empty())
        DeleteFileW(child.log.c_str());
    if (!depth_child.log.empty())
        DeleteFileW(depth_child.log.c_str());
    finalize_take_outputs(*s, created, finalized, cancelled, keep_unfinished);
    set_state(*s, FAILED(s->error.load())    ? State::failed
                  : (cancelled || !created) ? State::cancelled
                                            : State::completed);
    s->done.store(true, std::memory_order_release);
    clear_cached_plate(s.get());
}

// Numerical-only worker. The Present callback is the sole vector writer until
// ready is closed and admitted callbacks drain. No GPU/codec/audio is initialized.
// See CameraOnlyCapture.tla; this publishes a raw camera trace.
void finish_camera_only(std::shared_ptr<Session> s) noexcept {
    s->ready.store(true, std::memory_order_release);
    set_state(*s, State::recording);
    auto progress = s->written.load(std::memory_order_acquire);
    auto changed = GetTickCount64();
    while (!s->stopping.load(std::memory_order_acquire)) {
        {
            std::unique_lock<std::mutex> lock(s->wait_mutex);
            s->wake.wait_for(lock, std::chrono::milliseconds(20));
        }
        apply_deferred_stop(*s);
        const auto count = s->written.load(std::memory_order_acquire);
        if (count != progress) {
            progress = count;
            changed = GetTickCount64();
        }
        if (GetTickCount64() - changed > 10000)
            fail(*s, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                 L"Camera-only capture made no progress for 10 seconds.");
    }
    set_state(*s, State::finalizing);
    quiesce_producers(*s);
    const bool cancelled = decide_cancel(*s);
    if (!cancelled && SUCCEEDED(s->error.load())) {
        if (s->written.load() != s->max_frames || s->camera_partial ||
            s->camera_trace.size() != s->max_frames)
            fail(*s, E_FAIL, L"Camera-only capture ended before its complete frame budget.");
        else if (!write_camera_sidecar(*s))
            fail(*s, E_FAIL, L"Camera-only trace could not be published without overwrite.");
    }
    set_state(*s, FAILED(s->error.load()) ? State::failed
                  : cancelled             ? State::cancelled
                                          : State::completed);
    s->done.store(true, std::memory_order_release);
    clear_cached_plate(s.get());
    notify_all_locked(*s);
}
void encode(std::shared_ptr<Session> s) noexcept {
    if (s->camera_only) {
        finish_camera_only(s);
        return;
    }
    if (s->encoder == Encoder::ffmpeg) {
        encode_ffmpeg(s);
        return;
    }
    bool com_started = false, mf_started = false, created = false, finalized = false;
    MediaApi api;
    Com<IMFByteStream> file;
    Com<IMFSinkWriter> writer;
    Com<IMFSample> previous;
    DWORD stream = 0;
    std::uint64_t previous_pts = 0;
    FrameStamp previous_stamp;
    try {
        const auto deadline = GetTickCount64() + 10000;
        while (!s->configured.load(std::memory_order_acquire) &&
               !s->stopping.load(std::memory_order_acquire)) {
            {
                std::unique_lock<std::mutex> lock(s->wait_mutex);
                s->wake.wait_for(lock, std::chrono::milliseconds(20));
            }
            apply_deferred_stop(*s);
            if (GetTickCount64() > deadline)
                fail(*s, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                     L"Recording did not receive a game frame within 10 seconds. Restore the "
                     L"Deadlock window and retry. If it persists, export diagnostics.");
        }
        if (!s->stopping.load()) {
            HRESULT hr = api.load() ? S_OK : HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
            if (SUCCEEDED(hr))
                hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            com_started = SUCCEEDED(hr);
            if (SUCCEEDED(hr)) {
                hr = api.MFStartup(MF_VERSION, MFSTARTUP_FULL);
                mf_started = SUCCEEDED(hr);
            }
            if (SUCCEEDED(hr))
                hr = begin_writer(api, *s, file, writer, stream, created);
            if (FAILED(hr)) {
                wchar_t msg[256]{};
                std::swprintf(
                    msg, std::size(msg),
                    L"MP4 encoder could not start (0x%08lX). Switch Encoder to Auto (FFmpeg) "
                    L"in Video settings, or check the output path, Windows Media Feature Pack "
                    L"and H.264 encoder support.",
                    static_cast<unsigned long>(hr));
                fail(*s, hr, msg);
            } else {
                if (s->depth_enabled &&
                    !s->depth_output.begin(s->depth_directory.c_str(), s->depth_exr, false))
                    fail(
                        *s, s->depth_output.error(),
                        L"Could not create a new depth layer folder. Existing folders are never overwritten.");
                for (auto& frame : s->cpu)
                    frame.pixels.resize(std::size_t(s->width) * s->height * 4);
                if (SUCCEEDED(s->error.load())) {
                    set_state(*s, State::recording);
                    s->ready.store(true, std::memory_order_release);
                }
            }
        }
        const auto consume_next = [&](const wchar_t* failed) -> bool {
            const HRESULT hr =
                consume_frame(api, *s, writer.p, stream, previous, previous_pts, previous_stamp);
            if (FAILED(hr))
                fail(*s, hr, failed);
            return SUCCEEDED(hr);
        };
        std::uint64_t stop_deadline = 0;
        while (writer.p && SUCCEEDED(s->error.load()) && !s->cancel.load()) {
            apply_deferred_stop(*s);
            const bool stopping = s->stopping.load(std::memory_order_acquire);
            if (stopping && !stop_deadline) {
                set_state(*s, State::finalizing);
                stop_deadline = GetTickCount64() + 250;
            }
            const auto read = s->consumed.load(std::memory_order_relaxed);
            if (read != s->produced.load(std::memory_order_acquire)) {
                if (!consume_next(
                        L"Video encoding failed. Check available disk space and encoder support."))
                    break;
                continue;
            }
            if (stopping && (!s->gpu_pending.load(std::memory_order_acquire) ||
                             GetTickCount64() >= stop_deadline))
                break;
            std::unique_lock<std::mutex> lock(s->wait_mutex);
            s->wake.wait_for(lock, std::chrono::milliseconds(5));
        }
        quiesce_producers(*s);
        s->dropped.fetch_add(s->gpu_pending.exchange(0), std::memory_order_relaxed);
        while (writer.p && !s->cancel.load() && SUCCEEDED(s->error.load()) &&
               s->consumed.load() != s->produced.load(std::memory_order_acquire)) {
            if (!consume_next(L"Video encoding failed while finishing the last frames."))
                break;
        }
        if (writer.p && !s->cancel.load() && SUCCEEDED(s->error.load()) && previous.p) {
            const auto first = s->first_qpc.load(std::memory_order_acquire);
            const auto last = s->stop_qpc.load(std::memory_order_acquire);
            const auto elapsed =
                last > first ? clock_units(last - first, s->frequency, 10000000) : 0;
            const auto end = final_sample_end(
                previous_pts, (s->fixed_step || s->max_frames) ? s->fps : 0, elapsed);
            HRESULT hr =
                write_sample(*s, writer.p, stream, previous.p, previous_pts, end, previous_stamp);
            if (SUCCEEDED(hr))
                hr = writer->Finalize();
            finalized = SUCCEEDED(hr);
            if (FAILED(hr))
                fail(*s, hr, L"The MP4 file could not be finalized. Check available disk space.");
        } else if (writer.p && !s->cancel.load() && SUCCEEDED(s->error.load())) {
            fail_text(*s, E_FAIL, zero_frame_message(*s));
        }
    } catch (...) {
        fail(*s, E_OUTOFMEMORY,
             L"Video recording ran out of memory or the encoder could not continue.");
    }
    quiesce_producers(*s);
    const bool cancelled = decide_cancel(*s);
    if (cancelled || FAILED(s->error.load()))
        s->dropped.fetch_add(s->produced.load() - s->consumed.load() + (previous.p ? 1 : 0));
    previous.reset();
    writer.reset();
    if (file.p)
        file->Close();
    file.reset();
    if (mf_started)
        api.MFShutdown();
    if (com_started)
        CoUninitialize();
    api.unload();
    finalize_take_outputs(*s, created, finalized, cancelled, false);
    set_state(*s, FAILED(s->error.load())    ? State::failed
                  : (cancelled || !created) ? State::cancelled
                                            : State::completed);
    s->done.store(true, std::memory_order_release);
    clear_cached_plate(s.get());
}

bool initialize_resources(Session& s, IDXGISwapChain* swapchain, ID3D11Device* device,
                          ID3D11Texture2D* backbuffer, const D3D11_TEXTURE2D_DESC& desc) noexcept {
    HRESULT lost_hr = S_OK;
    if (!dx11::device_sentinel().check_alive(device, "video_init", &lost_hr)) {
        fail(s, FAILED(lost_hr) ? lost_hr : DXGI_ERROR_DEVICE_REMOVED,
             L"DirectX 11 GPU device lost before video capture started.");
        return false;
    }
    const bool rgba =
        desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    const bool bgra =
        desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const auto bytes = std::uint64_t(desc.Width) * desc.Height * 4;
    if ((!rgba && !bgra) || !desc.Width || !desc.Height || (desc.Width & 1) || (desc.Height & 1) ||
        desc.Width > kMaxDimension || desc.Height > kMaxDimension ||
        (s.depth_enabled ? bytes * 16 > kMemoryLimit * 2 : bytes * 8 > kMemoryLimit) ||
        desc.ArraySize != 1 || desc.MipLevels != 1) {
        fail(s, E_INVALIDARG,
             L"Recording requires an even-sized SDR BGRA/RGBA backbuffer, up to 8192 x 8192.");
        return false;
    }
    bool shutter_float32 = false;
    if (shutter::needs_accumulator(s.shutter, s.plate)) {
        const bool fits32 = bytes * 8 + bytes * 6 <= kMemoryLimit;
        const bool fits16 = bytes * 8 + bytes * 4 <= kMemoryLimit;
        if (!fits16) {
            fail(s, E_INVALIDARG,
                 L"Motion blur needs more video memory at this resolution. Lower the resolution "
                 L"or the motion blur samples.");
            return false;
        }
        shutter_float32 = fits32;
    }
    auto staging_desc = desc;
    staging_desc.SampleDesc = {1, 0};
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.MiscFlags = 0;
    HRESULT hr = S_OK;
    for (auto& slot : gpu.slots) {
        hr = device->CreateTexture2D(&staging_desc, nullptr, slot.staging.put());
        if (FAILED(hr))
            break;
    }
    if (SUCCEEDED(hr) && desc.SampleDesc.Count > 1) {
        UINT support = 0;
        hr = device->CheckFormatSupport(desc.Format, &support);
        if (SUCCEEDED(hr) && !(support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE))
            hr = E_NOTIMPL;
        auto resolved_desc = staging_desc;
        resolved_desc.Usage = D3D11_USAGE_DEFAULT;
        resolved_desc.CPUAccessFlags = 0;
        if (SUCCEEDED(hr))
            hr = device->CreateTexture2D(&resolved_desc, nullptr, gpu.resolved.put());
    }
    if (FAILED(hr)) {
        dx11::device_sentinel().check_result(hr, device, "video_staging_alloc");
        fail(s, hr, L"DirectX 11 could not allocate the bounded video readback buffers.");
        return false;
    }
    if (shutter::needs_accumulator(s.shutter, s.plate)) {
        if (s.shutter_uses_linear()) {
            if (!gpu.linear_accumulator.prepare(device, desc.Width, desc.Height, desc.Format)) {
                wchar_t message[192]{};
                std::swprintf(message, 192, L"Scene-linear motion blur could not start: %hs.",
                              gpu.linear_accumulator.last_error());
                fail(s, E_FAIL, message);
                return false;
            }
            s.shutter_float32 = true;
        } else {
            if (!gpu.accumulator.prepare(device, desc, s.shutter.samples, shutter_float32) &&
                (!shutter_float32 || !gpu.accumulator.prepare(device, desc, s.shutter.samples, false))) {
                wchar_t message[192]{};
                std::swprintf(message, 192, L"Motion blur could not start: %hs.",
                              gpu.accumulator.last_error());
                fail(s, E_FAIL, message);
                return false;
            }
            s.shutter_float32 = gpu.accumulator.float32();
        }
    }
    gpu.sub = {};
    (void)backbuffer;
    gpu.swapchain = swapchain;
    gpu.device = device;
    gpu.description = desc;
    gpu.cadence.frequency = s.frequency;
    gpu.cadence.fps = s.fps;
    s.width = desc.Width;
    s.height = desc.Height;
    s.rgba = rgba;
    s.configured.store(true, std::memory_order_release);
    notify_one_locked(s);
    return true;
}
}

namespace {
bool absolute_path(const wchar_t* path, std::size_t length) noexcept {
    const bool drive = length > 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    const bool unc = length > 3 && path[0] == L'\\' && path[1] == L'\\';
    return drive || unc;
}
}
bool start(const Options& options) noexcept {
    try {
        const wchar_t* path = options.path;
        if (!path || !*path || std::wcslen(path) > 1023)
            return reject_start(L"Recording output path is empty or too long.");
        if (options.fps != 30 && options.fps != 60 && options.fps != 120 && options.fps != 300 &&
            options.fps != 600)
            return reject_start(L"Recording FPS must be 30, 60, 120, 300, or 600.");
        if (options.bitrate < 1000000 || options.bitrate > 100000000)
            return reject_start(L"Recording bitrate must be between 1 Mbps and 100 Mbps.");
        if (options.max_frames > kMaxFrames)
            return reject_start(
                L"Video frame limit exceeds the maximum supported bound (1,000,000 frames).");
        const auto angle = static_cast<std::uint32_t>(options.shutter_angle_deg);
        if (!shutter::valid_samples(options.shutter_samples) ||
            !(float(angle) == options.shutter_angle_deg) || !shutter::valid_angle(angle) ||
            (options.shutter_samples > 1 && (!options.fixed_step || options.camera_only)))
            return reject_start(L"Motion-blur shutter settings are invalid.");
        const auto length = std::wcslen(path);
        const bool mp4 = length >= 4 && _wcsicmp(path + length - 4, L".mp4") == 0;
        const bool mkv = length >= 4 && _wcsicmp(path + length - 4, L".mkv") == 0;
        const bool mov = length >= 4 && _wcsicmp(path + length - 4, L".mov") == 0;
        const bool json = length >= 5 && _wcsicmp(path + length - 5, L".json") == 0;
        if (options.camera_only &&
            (!json || !options.fixed_step || !options.shot_only || !options.camera_track ||
             !options.max_frames || options.depth || options.depth_exr || options.white_clear ||
             options.encoder != Encoder::media_foundation || options.codec != Codec::auto_select))
            return reject_start(L"Camera-only capture requires fixed-step shot-only JSON settings with a frame limit.");
        if (!absolute_path(path, length) || length < 4 ||
            (options.camera_only ? !json : (!mp4 && !mkv && !mov)))
            return reject_start(L"Recording output path must be an absolute path with a supported extension.");
        if (options.camera_only && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
            return reject_start(L"Camera-only output file already exists.");
        if (mov && options.encoder != Encoder::ffmpeg)
            return reject_start(L"MOV output requires the FFmpeg encoder.");
        if (options.encoder == Encoder::ffmpeg) {
            const wchar_t* ffmpeg = options.ffmpeg;
            if (!ffmpeg || !*ffmpeg)
                return reject_start(L"FFmpeg encoder path is missing.");
            const auto ffmpeg_length = std::wcslen(ffmpeg);
            if (ffmpeg_length > 32767 || !absolute_path(ffmpeg, ffmpeg_length) || ffmpeg_length < 4)
                return reject_start(L"FFmpeg encoder path must be a valid absolute path.");
            if (options.codec == Codec::lossless && !mkv)
                return reject_start(L"Lossless codec requires an MKV output path.");
        }
        std::lock_guard<std::mutex> lock(control_mutex);
        if (current && !current->done.load(std::memory_order_acquire))
            return false;
        if (!encoder_thread)
            encoder_thread = new std::thread;
        if (encoder_thread->joinable())
            encoder_thread->join();
        deferred_stop.store(0);
        deferred_stop_qpc.store(0);
        // Path state belongs to one take. A completed path from an earlier take
        // must not make a later free-camera take drop its repeated frames.
        gPathPlaying.store(false, std::memory_order_release);
        gPathCompleted.store(false, std::memory_order_release);
        gPathPhase.store(0, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> camera_lock(gCameraMutex);
            gCameraValid = false;
            gCameraPhase = -1;
        }
        auto next = std::make_shared<Session>();
        next->path = path;
        next->staging = options.camera_only ? next->path : partial_path(next->path);
        next->fps = options.fps;
        next->bitrate = options.bitrate;
        next->encoder = options.encoder;
        next->codec = options.codec;
        next->quality = options.quality;
        next->preset = options.preset;
        next->fixed_step = options.fixed_step;
        next->plate = options.plate;
        next->clean_world_plate = options.clean_world_plate;
        next->depth_enabled = options.depth;
        next->depth_exr = options.depth_exr;
        next->aov_mask = options.aov_mask;
        next->aov_flags = options.aov_flags;
        next->aov_tap_mode = options.aov_tap_mode;
        next->aov_compression = options.aov_compression;
        next->aov_tile_size = options.aov_tile_size;
        next->aov_exposure_scale = options.aov_exposure_scale;
        if (options.aov_dir && *options.aov_dir) {
            const auto aov_len = std::wcslen(options.aov_dir);
            if (!absolute_path(options.aov_dir, aov_len))
                return reject_start_locked(L"AOV output directory must be an absolute path.");
            next->aov_dir = options.aov_dir;
        }
        if (next->aov_needs_any_exr() && next->aov_dir.empty())
            return reject_start_locked(L"AOV EXR output requires an AOV output directory.");
        if (next->aov_needs_any_exr() &&
            (next->aov_tile_size != 0 || (next->aov_flags & aov::kFlagTiledExr) != 0))
            return reject_start_locked(L"Tiled AOV EXR output is not supported.");
        if (next->aov_needs_crypto()) {
            if (next->aov_needs_hdr_tap()) {
                next->crypto_dir =
                    (std::filesystem::path(next->aov_dir).parent_path() / L"cryptomatte").wstring();
            } else {
                next->crypto_dir = next->aov_dir;
            }
        }
        next->shot_only = options.shot_only;
        next->white_clear = options.white_clear;
        next->camera_enabled = options.camera_track;
        next->camera_only = options.camera_only;
        next->max_frames = options.max_frames;
        if (!shutter::valid_profile(options.shutter_profile) ||
            options.odt_mode > odt_hlsl::kOdtMax || options.lut_shaper > odt_hlsl::kShaperMax)
            return reject_start_locked(L"Shutter profile, ODT mode, or LUT shaper is invalid.");
        next->shutter = shutter::plan(options.shutter_samples, angle,
                                      static_cast<shutter::Profile>(options.shutter_profile),
                                      options.shutter_centered);
        next->shutter_angle = angle;
        next->shutter_linear = options.shutter_linear;
        next->odt_mode = options.odt_mode;
        next->lut_shaper = options.lut_shaper;
        if (options.camera_only)
            next->camera_trace.reserve(std::min<std::size_t>(options.max_frames, kCameraFrameLimit));
        if (options.ffmpeg)
            next->ffmpeg = options.ffmpeg;
        if (next->depth_enabled) {
            if (next->encoder != Encoder::ffmpeg)
                return reject_start_locked(L"Depth layer export requires the FFmpeg encoder.");
            const auto slash = next->path.find_last_of(L"\\/");
            if (slash == std::wstring::npos || slash + 1 >= next->path.size())
                return reject_start_locked(L"Recording output path must contain a filename.");
            next->depth_directory = next->path.substr(0, slash + 1) + L"depth";
            next->depth_video_path = next->depth_directory + L"\\depth.mov";
        }
        LARGE_INTEGER frequency{};
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
            return reject_start_locked(L"High-resolution performance counter is unavailable.");
        gStartError.store(L"", std::memory_order_release);
        next->frequency = std::uint64_t(frequency.QuadPart);
        *encoder_thread = std::thread(encode, next);
        cached.depth.store(options.depth, std::memory_order_release);
        const bool needs_hdr = next->aov_needs_hdr_tap() || next->shutter_uses_linear();
        const std::uint32_t needs_crypto = next->aov_mask & aov::kMaskCryptoAny;
        cached.hdr_tap.store(needs_hdr, std::memory_order_release);
        cached.hdr_tap_mode.store(next->aov_tap_mode, std::memory_order_release);
        cached.hdr_tap_require_proof.store((next->aov_flags & aov::kFlagRequireHdrProof) != 0,
                                           std::memory_order_release);
        cached.crypto_mask.store(needs_crypto, std::memory_order_release);
        gAovExrWritten.store(0, std::memory_order_relaxed);
        gAovExrFailed.store(0, std::memory_order_relaxed);
        hdr_tap::set_recording_armed(needs_hdr);
        player_capture::crypto_set_armed(needs_crypto != 0u, needs_crypto);
        // A lock-free status() reader must see this take, never the previous
        // take's terminal state or counters.
        cached.width.store(0);
        cached.height.store(0);
        cached.fps.store(next->fps);
        cached.error_code.store(0);
        cached.written.store(0);
        cached.dropped.store(0);
        cached.duration.store(0);
        cached.first_qpc.store(0);
        cached.frequency.store(next->frequency);
        cached.plate.store(static_cast<std::uint8_t>(next->plate), std::memory_order_release);
        cached.clean_world_plate.store(next->clean_world_plate, std::memory_order_release);
        cached.shutter_samples.store(next->shutter.samples, std::memory_order_release);
        cached.shutter_sub_steps.store(next->shutter.sub_steps, std::memory_order_release);
        cached.shutter_sharp.store(next->shutter.sharp, std::memory_order_release);
        cached.shutter_centered.store(next->shutter.centered, std::memory_order_release);
        cached.shutter_linear.store(next->shutter_uses_linear(), std::memory_order_release);
        std::atomic_store(&cached_owner, std::shared_ptr<const Session>(next));
        cached.state.store(State::starting, std::memory_order_release);
        current = std::move(next);
        return true;
    } catch (...) {
        return false;
    }
}
bool start(const wchar_t* path, std::uint32_t fps, std::uint32_t bitrate) noexcept {
    Options options;
    options.path = path;
    options.fps = fps;
    options.bitrate = bitrate;
    options.encoder = Encoder::media_foundation;
    options.codec = Codec::auto_select;
    return start(options);
}
void stop(bool cancel) noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        if (current && !current->done.load(std::memory_order_acquire))
            request_stop(*current, cancel);
        return;
    }
    std::uint64_t unset = 0;
    deferred_stop_qpc.compare_exchange_strong(unset, now_qpc());
    unsigned request = deferred_stop.load(std::memory_order_relaxed);
    const unsigned wanted = cancel ? 2 : 1;
    while (request < wanted && !deferred_stop.compare_exchange_weak(request, wanted)) {
    }
}
State current_state() noexcept {
    if (const auto owner = std::atomic_load(&cached_owner))
        return owner->state.load(std::memory_order_acquire);
    return State::idle;
}
Status status() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    Status result;
    if (!lock.owns_lock()) {
        result.state = cached.state.load(std::memory_order_acquire);
        result.width = cached.width.load();
        result.height = cached.height.load();
        result.fps = cached.fps.load();
        result.error_code = cached.error_code.load();
        result.frames_written = cached.written.load();
        result.frames_dropped = cached.dropped.load();
        result.duration_100ns = cached.duration.load();
        result.first_qpc = cached.first_qpc.load();
        result.qpc_frequency = cached.frequency.load();
        const auto owner = std::atomic_load(&cached_owner);
        const auto* start_err = gStartError.load(std::memory_order_acquire);
        if (start_err && *start_err && (!owner || owner->done.load(std::memory_order_acquire))) {
            std::wcsncpy(result.error, start_err, 255);
            if (result.error_code == 0)
                result.error_code = std::uint32_t(E_INVALIDARG);
        } else if (owner) {
            std::wcsncpy(result.error, owner->error_text.load(std::memory_order_acquire), 255);
        }
        return result;
    }
    if (!current) {
        const auto* start_err = gStartError.load(std::memory_order_acquire);
        if (start_err && *start_err) {
            result.error_code = std::uint32_t(E_INVALIDARG);
            std::wcsncpy(result.error, start_err, 255);
        }
        return result;
    }
    const auto& s = *current;
    result.state = s.state.load(std::memory_order_acquire);
    if (s.configured.load(std::memory_order_acquire)) {
        result.width = s.width;
        result.height = s.height;
    }
    result.fps = s.fps;
    const auto* start_err = gStartError.load(std::memory_order_acquire);
    if (start_err && *start_err && s.done.load(std::memory_order_acquire)) {
        result.error_code = std::uint32_t(E_INVALIDARG);
        std::wcsncpy(result.error, start_err, 255);
    } else {
        result.error_code = std::uint32_t(s.error.load());
        const auto* message = s.error_text.load(std::memory_order_acquire);
        std::wcsncpy(result.error, message, 255);
    }
    result.frames_written = s.written.load();
    result.frames_dropped = s.dropped.load();
    result.duration_100ns = s.duration.load();
    result.first_qpc = s.first_qpc.load();
    result.qpc_frequency = s.frequency;
    cached.width.store(result.width);
    cached.height.store(result.height);
    cached.fps.store(result.fps);
    cached.error_code.store(result.error_code);
    cached.written.store(result.frames_written);
    cached.dropped.store(result.frames_dropped);
    cached.duration.store(result.duration_100ns);
    cached.first_qpc.store(result.first_qpc);
    cached.frequency.store(result.qpc_frequency);
    cached.state.store(result.state, std::memory_order_release);
    return result;
}
bool wants_depth() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool wanted = current && current->depth_enabled;
        cached.depth.store(wanted, std::memory_order_release);
        return wanted;
    }
    return cached.depth.load(std::memory_order_acquire);
}
bool wants_hdr_tap() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool wanted = current && !current->done.load(std::memory_order_acquire) &&
                            (current->aov_needs_hdr_tap() || current->shutter_uses_linear());
        cached.hdr_tap.store(wanted, std::memory_order_release);
        return wanted;
    }
    return cached.hdr_tap.load(std::memory_order_acquire);
}
std::uint32_t hdr_tap_mode() noexcept {
    return cached.hdr_tap_mode.load(std::memory_order_acquire);
}
bool hdr_tap_require_proof() noexcept {
    return cached.hdr_tap_require_proof.load(std::memory_order_acquire);
}
bool wants_crypto() noexcept {
    return cached.crypto_mask.load(std::memory_order_acquire) != 0u;
}
std::uint32_t crypto_mask() noexcept {
    return cached.crypto_mask.load(std::memory_order_acquire);
}
void aov_exr_counts(std::uint64_t& written, std::uint64_t& failed) noexcept {
    written = gAovExrWritten.load(std::memory_order_relaxed);
    failed = gAovExrFailed.load(std::memory_order_relaxed);
}
bool wants_white_clear() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool wanted = current && current->white_clear;
        cached.white_clear.store(wanted, std::memory_order_release);
        return wanted;
    }
    return cached.white_clear.load(std::memory_order_acquire);
}
bool wants_shot_only() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool wanted = current && current->shot_only;
        cached.shot_only.store(wanted, std::memory_order_release);
        return wanted;
    }
    return cached.shot_only.load(std::memory_order_acquire);
}
double learned_capture_rate(bool depth, bool depth_exr) noexcept {
    return learned_rates[estimate::rate_kind(depth, depth_exr)].load(std::memory_order_relaxed);
}
bool wants_fixed_step() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool wanted =
            current && !current->done.load(std::memory_order_acquire) && current->fixed_step;
        cached.fixed_step.store(wanted, std::memory_order_release);
        return wanted;
    }
    return cached.fixed_step.load(std::memory_order_acquire);
}
std::uint32_t fixed_step_fps() noexcept {
    // The same lock-free fallback as wants_fixed_step: the cached rate belongs
    // to the take that set the cached fixed-step flag.
    if (!wants_fixed_step())
        return 0;
    const auto fps = cached.fps.load(std::memory_order_acquire);
    if (fps != 30 && fps != 60 && fps != 120 && fps != 300 && fps != 600)
        return 0;
    const auto plan = shutter_plan();
    return fps * plan.sub_steps;
}
ShutterPlan shutter_plan() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool active = current && !current->done.load(std::memory_order_acquire);
        const auto plan = active ? current->shutter : shutter::Plan{};
        cached.shutter_samples.store(plan.samples, std::memory_order_release);
        cached.shutter_sub_steps.store(plan.sub_steps, std::memory_order_release);
        cached.shutter_sharp.store(plan.sharp, std::memory_order_release);
        cached.shutter_centered.store(plan.centered, std::memory_order_release);
        cached.shutter_linear.store(active && current->shutter_uses_linear(),
                                    std::memory_order_release);
        return {plan.samples, plan.sub_steps, plan.sharp};
    }
    ShutterPlan plan;
    plan.samples = cached.shutter_samples.load(std::memory_order_acquire);
    plan.sub_steps = cached.shutter_sub_steps.load(std::memory_order_acquire);
    plan.sharp = cached.shutter_sharp.load(std::memory_order_acquire);
    const bool centered = cached.shutter_centered.load(std::memory_order_acquire);
    const auto expected =
        shutter::plan(plan.samples,
                      plan.sub_steps == plan.samples        ? 360u
                      : plan.sub_steps == plan.samples * 2  ? 180u
                                                            : 90u,
                      shutter::Profile::Box, centered);
    if (expected.sub_steps != plan.sub_steps || expected.sharp != plan.sharp)
        return {};
    return plan;
}
bool shutter_accumulating() noexcept {
    const auto plan = shutter_plan();
    return plan.sub_steps > 1 && shutter::accumulates(current_plate());
}
bool shutter_linear_active() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool lin = current && !current->done.load(std::memory_order_acquire) &&
                         current->shutter_uses_linear();
        cached.shutter_linear.store(lin, std::memory_order_release);
        return lin;
    }
    return cached.shutter_linear.load(std::memory_order_acquire);
}
void set_resolve_hook(ResolveHook hook) noexcept {
    gResolveHook.store(hook, std::memory_order_release);
}
void set_lut_provider_hook(LutProviderHook hook) noexcept {
    gLutProviderHook.store(hook, std::memory_order_release);
}
Plate current_plate() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool active = current && !current->done.load(std::memory_order_acquire);
        const auto plate = active ? current->plate : Plate::Unspecified;
        cached.plate.store(static_cast<std::uint8_t>(plate), std::memory_order_release);
        cached.clean_world_plate.store(active ? current->clean_world_plate : false,
                                       std::memory_order_release);
        return plate;
    }
    return static_cast<Plate>(cached.plate.load(std::memory_order_acquire));
}
bool clean_world_plate() noexcept {
    std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        const bool active = current && !current->done.load(std::memory_order_acquire);
        const bool clean = active ? current->clean_world_plate : false;
        cached.clean_world_plate.store(clean, std::memory_order_release);
        return clean;
    }
    return cached.clean_world_plate.load(std::memory_order_acquire);
}
bool post_fx_allowed() noexcept {
    const Plate plate = current_plate();
    return post_fx_allowed_on(plate, plate == Plate::World && clean_world_plate());
}
void publish_path_replay_time(bool playing, double phase, bool completed,
                              const CameraSample* camera) noexcept {
    gPathCompleted.store(completed, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(gCameraMutex);
        gCameraValid = playing && std::isfinite(phase) && camera != nullptr;
        gCameraPhase = phase;
        if (gCameraValid) {
            gCamera = *camera;
            ++gCameraSerial;
        }
    }
    if (playing && std::isfinite(phase)) {
        gPathPhase.store(phase, std::memory_order_relaxed);
        gPathPlaying.store(true, std::memory_order_release);
        return;
    }
    gPathPlaying.store(false, std::memory_order_release);
}
bool path_replay_time(double& seconds) noexcept {
    if (!gPathPlaying.load(std::memory_order_acquire))
        return false;
    const auto phase = gPathPhase.load(std::memory_order_relaxed);
    if (!std::isfinite(phase) || phase < 0)
        return false;
    seconds = phase;
    return true;
}
bool present_should_capture(State state, bool editor_focused) noexcept {
    return editor_focused || active(state);
}
namespace {
enum class DepthStep { queued, skipped, failed };
DepthStep enqueue_depth(Session& s, ID3D11Device* device, ID3D11DeviceContext* context,
                        const depth::SceneFrame* scene, double replay_time) noexcept {
    depth::ProjectionBuffer calibration[14]{};
    const auto count = scene ? scene->calibration(calibration, 14) : 0;
    const bool scene_ready = scene && scene->result == depth::SceneResult::ready && count > 0 &&
                             scene->width && scene->height;
    const auto fail_scene = [&]() {
        wchar_t detail[560]{};
        if (MultiByteToWideChar(CP_UTF8, 0, depth::scene_diagnostic(), -1, detail, 559) <= 0)
            detail[0] = 0;
        std::wstring message =
            L"A verified scene depth and replay time were not available for this color frame. (";
        message += detail;
        message += L")";
        fail_text(s, E_FAIL, message);
    };
    if (!scene_ready) {
        if (gpu.submitted == 0) {
            const auto skips =
                s.capture_scene_skips.fetch_add(1, std::memory_order_relaxed) + 1;
            if (skips == 1)
                s.scene_skip_since.store(GetTickCount64(), std::memory_order_relaxed);
            const auto since = s.scene_skip_since.load(std::memory_order_relaxed);
            if (since && GetTickCount64() - since > 10000) {
                wchar_t detail[560]{};
                if (MultiByteToWideChar(CP_UTF8, 0, depth::scene_diagnostic(), -1, detail,
                                        559) <= 0)
                    detail[0] = 0;
                wchar_t message[768]{};
                std::swprintf(
                    message, 768,
                    L"The shot never produced a verified scene frame; %llu rendered frames were skipped. (%s)",
                    static_cast<unsigned long long>(skips), detail);
                fail_text(s, E_FAIL, message);
                return DepthStep::failed;
            }
            return DepthStep::skipped;
        }
        fail_scene();
        return DepthStep::failed;
    }
    if (!std::isfinite(replay_time) || replay_time < 0) {
        fail_scene();
        return DepthStep::failed;
    }
    const depth::DepthViewportRect vp =
        scene->viewport.valid() ? scene->viewport
                                : depth::DepthViewportRect::full(scene->width, scene->height);
    const depth::DepthViewportRect calib_vp =
        scene->view_viewport().valid() ? scene->view_viewport() : vp;
    const depth::Frame metadata{vp.vp_w, vp.vp_h, gpu.submitted, replay_time, {}, 0, vp, calib_vp};
    if (gpu.depth_queue.enqueue(device, context, scene->texture(), metadata, calibration,
                                count) != depth::ReadbackResult::ready) {
        fail(s, E_FAIL, L"Could not queue depth with the current color frame.");
        return DepthStep::failed;
    }
    return DepthStep::queued;
}
void copy_backbuffer(ID3D11DeviceContext* context, GpuSlot& slot, ID3D11Texture2D* backbuffer,
                     const D3D11_TEXTURE2D_DESC& desc) noexcept {
    if (gpu.resolved.p) {
        context->ResolveSubresource(gpu.resolved.p, 0, backbuffer, 0, desc.Format);
        context->CopyResource(slot.staging.p, gpu.resolved.p);
    } else {
        context->CopyResource(slot.staging.p, backbuffer);
    }
}
void submit_frame(Session& s, GpuSlot& slot, std::uint64_t pts) noexcept {
    slot.stamp.capture_time = double(pts) / 10000000.0;
    slot.pts = pts;
    ++gpu.submitted;
    const auto admitted = s.capture_submitted.fetch_add(1, std::memory_order_relaxed) + 1;
    s.gpu_pending.store(gpu.submitted - gpu.drained, std::memory_order_release);
    if (!frame_admission_open(admitted, s.max_frames))
        request_stop(s, false);
}

// Resolves the blended sub-frames into the frame's staging slot; the Post-FX
// hook draws grain once on the resolved frame first.
bool resolve_sub_frames(Session& s, ID3D11Device* device, ID3D11DeviceContext* context,
                        GpuSlot& slot) noexcept {
    if (s.shutter_uses_linear()) {
        ID3D11ShaderResourceView* lut_srv = nullptr;
        std::uint32_t lut_size = 0;
        float lut_min[3]{0.0f, 0.0f, 0.0f};
        float lut_max[3]{1.0f, 1.0f, 1.0f};
        if (s.odt_mode == ::odt_hlsl::kOdtCustomLut) {
            if (const auto lut_hook = gLutProviderHook.load(std::memory_order_acquire))
                lut_hook(device, lut_srv, lut_size, lut_min, lut_max);
        }
        if (!gpu.linear_accumulator.resolve(context, gpu.sub.weight_sum, s.odt_mode, s.lut_shaper,
                                            lut_srv, lut_size, lut_min, lut_max)) {
            fail(s, E_FAIL, L"Scene-linear motion blur resolve failed; recording stopped.");
            return false;
        }
        if (s.aov_needs_hdr_tap()) {
            const bool req_proof = (s.aov_flags & aov::kFlagRequireHdrProof) != 0;
            if (!gpu.linear_accumulator.readback_hdr(device, context, gpu.sub.last_tap_point,
                                                     req_proof, hdr_tap::session_proven_hdr(),
                                                     slot.hdr)) {
                fail(s, E_FAIL,
                     L"Scene-linear HDR shutter EXR readback failed or missed >1.0 HDR proof; "
                     L"recording stopped rather than substituting SDR.");
                return false;
            }
            hdr_tap::record_resolved_proof(slot.hdr.width, slot.hdr.height, slot.hdr.tap_point,
                                           slot.hdr.proof);
        }
        if (const auto hook = gResolveHook.load(std::memory_order_acquire))
            hook(device, context, gpu.linear_accumulator.resolved_sdr(), slot.stamp.phase,
                 gpu.submitted);
        context->CopyResource(slot.staging.p, gpu.linear_accumulator.resolved_sdr());
        gpu.sub.resolved = true;
        return true;
    }
    if (!gpu.accumulator.resolve(context, gpu.sub.added, gpu.sub.weight_sum)) {
        fail(s, E_FAIL, L"Motion blur accumulation failed; recording stopped.");
        return false;
    }
    if (const auto hook = gResolveHook.load(std::memory_order_acquire))
        hook(device, context, gpu.accumulator.resolved(), slot.stamp.phase, gpu.submitted);
    context->CopyResource(slot.staging.p, gpu.accumulator.resolved());
    gpu.sub.resolved = true;
    return true;
}
bool resolve_sub_crypto(Session& s, ID3D11Device* device, ID3D11DeviceContext* context,
                        GpuSlot& slot) noexcept {
    if (!s.aov_needs_crypto() || gpu.sub.crypto_added == 0 || slot.crypto.valid())
        return true;
    const bool ok = player_capture::crypto_resolve_frame(
        device, context, s.aov_mask & aov::kMaskCryptoAny, gpu.sub.crypto_weight_sum, slot.crypto);
    if (!ok || slot.crypto.overflow || !slot.crypto.valid()) {
        fail(s, E_FAIL,
             slot.crypto.overflow
                 ? L"Cryptomatte ID limit (65,536) exceeded; recording stopped fail-closed."
                 : L"Cryptomatte multi-sample shutter resolve failed; recording stopped.");
        return false;
    }
    return true;
}
void close_sub_frame(Session& s, GpuSlot& slot, bool complete) noexcept {
    auto& sub = gpu.sub;
    const auto steps = s.shutter.sub_steps;
    slot.stamp.audio = {};
    if (sub.has_audio_first) {
        const auto& first = sub.audio_first;
        MovieAudioSample last{};
        const bool locked = !complete || (movie_audio_sample(last) && last.take == first.take &&
                                          last.movie_frame == first.movie_frame + steps - 1);
        if (locked)
            movie_audio_span(first.take, first.movie_frame, steps, first.movie_fps,
                             slot.stamp.audio);
    }
    submit_frame(s, slot,
                 std::uint64_t(gpu.submitted) * 10000000ull / std::max<std::uint32_t>(1, s.fps));
}
void finish_open_sub_frame(Session& s, ID3D11Device* device,
                           ID3D11DeviceContext* context) noexcept {
    auto& sub = gpu.sub;
    if (shutter::keep_open_frame(sub.index, sub.sharp_taken) && !sub.void_frame) {
        auto& slot = gpu.slots[gpu.submitted % kSlots];
        if (shutter::accumulates(s.plate) && !sub.resolved &&
            !resolve_sub_frames(s, device, context, slot)) {
            sub = {};
            return;
        }
        if (s.aov_needs_crypto() && !resolve_sub_crypto(s, device, context, slot)) {
            sub = {};
            return;
        }
        close_sub_frame(s, slot, false);
    }
    sub = {};
}
void capture_sub_frame(Session& s, ID3D11Device* device, ID3D11DeviceContext* context,
                       ID3D11Texture2D* backbuffer, const D3D11_TEXTURE2D_DESC& desc,
                       const depth::SceneFrame* scene, double replay_time, bool native_clock,
                       CaptureTrace::Sample* timing,
                       const hdr_tap::GpuTapView* hdr_gpu) noexcept {
    auto& sub = gpu.sub;
    const auto step = shutter::schedule(s.shutter, sub.index);
    const bool blend = shutter::accumulates(s.plate);
    auto& slot = gpu.slots[gpu.submitted % kSlots];
    if (step.open) {
        if (gpu.submitted - gpu.drained >= kSlots) {
            if (timing)
                timing->outcome = CaptureTrace::queue_full;
            fail(s, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                 L"Frame-accurate export could not capture every frame. Recording stopped.");
            return;
        }
        sub = {};
        slot.hdr = {};
        slot.crypto = {};
        sub.has_audio_first = movie_audio_sample(sub.audio_first);
        if (sub.has_audio_first) {
            gpu.last_shutter_movie_take = sub.audio_first.take;
            gpu.last_shutter_movie_frame = sub.audio_first.movie_frame;
        }
        std::uint64_t zero = 0;
        s.first_qpc.compare_exchange_strong(zero, now_qpc(), std::memory_order_release);
    } else if (sub.has_audio_first) {
        MovieAudioSample cur_audio{};
        if (movie_audio_sample(cur_audio) && cur_audio.take == sub.audio_first.take) {
            gpu.last_shutter_movie_take = cur_audio.take;
            gpu.last_shutter_movie_frame = cur_audio.movie_frame;
        }
    }
    const float w_k =
        step.blend ? shutter::weight(s.shutter.profile, step.sample_index, s.shutter.samples)
                   : 0.0f;
    if (step.blend && blend && !sub.void_frame) {
        if (s.shutter_uses_linear()) {
            if (!hdr_gpu || !hdr_gpu->valid()) {
                fail(s, E_FAIL,
                     L"Pre-tonemap HDR tap missed during scene-linear motion blur; recording "
                     L"stopped rather than substituting SDR.");
                return;
            }
            if (!gpu.linear_accumulator.add_hdr(context, hdr_gpu->srv, w_k, sub.added == 0)) {
                fail(s, E_FAIL, L"Scene-linear motion blur accumulation failed; recording stopped.");
                return;
            }
            sub.last_tap_point = hdr_gpu->tap_point;
        } else {
            if (!gpu.accumulator.add(context, backbuffer, sub.added == 0, w_k)) {
                fail(s, E_FAIL, L"Motion blur accumulation failed; recording stopped.");
                return;
            }
        }
        sub.weight_sum += w_k;
        ++sub.added;
    }
    if (step.blend && s.aov_needs_crypto() && !sub.void_frame) {
        if (!player_capture::crypto_deposit_sample(device, context, w_k, sub.crypto_added == 0)) {
            fail(s, E_FAIL, L"Cryptomatte multi-sample deposit failed; recording stopped.");
            return;
        }
        sub.crypto_weight_sum += w_k;
        ++sub.crypto_added;
    }
    if (step.sharp && !sub.void_frame) {
        if (s.depth_enabled) {
            const auto queued = enqueue_depth(s, device, context, scene, replay_time);
            if (queued == DepthStep::failed)
                return;
            // A first frame whose scene is not ready skips one whole output
            // frame and keeps the grid, so every layer take stays aligned.
            sub.void_frame = queued == DepthStep::skipped;
        }
        if (!sub.void_frame) {
            slot.stamp = {replay_time, native_clock};
            if (s.camera_enabled && native_clock) {
                std::lock_guard<std::mutex> lock(gCameraMutex);
                slot.stamp.has_camera =
                    gCameraValid && std::abs(gCameraPhase - replay_time) < 1e-9;
                slot.stamp.camera = gCamera;
            }
            if (!blend)
                copy_backbuffer(context, slot, backbuffer, desc);
            sub.sharp_taken = true;
        }
    }
    if (step.resolve && blend && !sub.void_frame && !resolve_sub_frames(s, device, context, slot))
        return;
    if (step.resolve && s.aov_needs_crypto() && !sub.void_frame &&
        !resolve_sub_crypto(s, device, context, slot))
        return;
    if (timing)
        timing->outcome =
            step.close && !sub.void_frame ? CaptureTrace::admitted : CaptureTrace::other;
    if (step.close) {
        if (!sub.void_frame)
            close_sub_frame(s, slot, true);
        sub = {};
        return;
    }
    ++sub.index;
}
}
void capture(IDXGISwapChain* swapchain, ID3D11Device* device, ID3D11DeviceContext* context,
             const depth::SceneFrame* scene, double replay_time, bool native_clock,
             hdr_tap::CapturedFrame* hdr, crypto::CapturedFrame* crypto_frame,
             const hdr_tap::GpuTapView* hdr_gpu) noexcept {
    gCaptureAttempts.fetch_add(1, std::memory_order_relaxed);
    if (!swapchain || !device || !context)
        return;
    std::shared_ptr<Session> session;
    {
        std::unique_lock<std::mutex> lock(control_mutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            gCaptureNoLock.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        session = current;
    }
    if (!session || session->done.load(std::memory_order_acquire)) {
        gpu.clear();
        return;
    }
    auto& s = *session;
    const auto capture_entry = s.max_frames ? now_qpc() : 0;
    s.capture_calls.fetch_add(1, std::memory_order_relaxed);
    apply_deferred_stop(s);
    if (gpu.owner != session) {
        if (s.stopping.load(std::memory_order_acquire))
            return;
        gpu.clear();
        gpu.owner = session;
    }
    if (FAILED(s.error.load()) || s.cancel.load())
        return;
    HRESULT dev_hr = S_OK;
    if (!dx11::device_sentinel().check_alive(device, "video_capture", &dev_hr)) {
        fail(s, FAILED(dev_hr) ? dev_hr : DXGI_ERROR_DEVICE_REMOVED,
             L"DirectX 11 GPU device lost during video capture; recording stopped.");
        return;
    }
    const auto read_backbuffer = [&](Com<ID3D11Texture2D>& texture,
                                     D3D11_TEXTURE2D_DESC& texture_desc) {
        HRESULT hr = swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                          reinterpret_cast<void**>(texture.put()));
        if (FAILED(hr)) {
            dx11::device_sentinel().check_result(hr, device, "video_get_buffer");
            fail(s, hr, L"The game's DirectX 11 backbuffer became unavailable.");
            return false;
        }
        texture->GetDesc(&texture_desc);
        return true;
    };
    Com<ID3D11Texture2D> backbuffer;
    D3D11_TEXTURE2D_DESC desc{};
    HRESULT hr = S_OK;
    if (!s.camera_only && !s.configured.load(std::memory_order_acquire)) {
        if (s.stopping.load() || !read_backbuffer(backbuffer, desc))
            return;
        initialize_resources(s, swapchain, device, backbuffer.p, desc);
        return;
    }
    ProducerScope producer(s);
    if (!producer.admitted()) {
        if (!s.camera_only)
            s.capture_not_ready.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (s.camera_only && s.stopping.load())
        return;
    if (!read_backbuffer(backbuffer, desc))
        return;
    if (s.camera_only) {
        if (!desc.Width || !desc.Height || desc.Width > 32768 || desc.Height > 32768) {
            fail(s, E_FAIL, L"Camera-only capture received invalid output dimensions.");
            return;
        }
        if (!s.configured.load(std::memory_order_acquire)) {
            s.width = desc.Width;
            s.height = desc.Height;
            s.configured.store(true, std::memory_order_release);
        } else if (s.width != desc.Width || s.height != desc.Height) {
            fail(s, E_FAIL, L"Camera-only capture output dimensions changed.");
            return;
        }
        if (!native_clock) {
            if (!s.camera_trace.empty())
                fail(s, E_FAIL, L"Camera-only capture lost its verified native path clock.");
            return;
        }
        CameraSample camera{};
        std::uint64_t serial = 0;
        {
            std::lock_guard<std::mutex> lock(gCameraMutex);
            if (!gCameraValid || std::abs(gCameraPhase - replay_time) >= 1e-9) {
                fail(s, E_FAIL, L"Camera-only capture has no camera for this rendered phase.");
                return;
            }
            serial = gCameraSerial;
            camera = gCamera;
        }
        if (serial == s.camera_view_serial)
            return;
        s.camera_view_serial = serial;
        const auto count = s.camera_trace.size();
        if (count && std::abs(replay_time - s.camera_trace.back().phase) < 1e-9) {
            if (gPathCompleted.load(std::memory_order_acquire))
                request_stop(s, false);
            return;
        }
        bool valid = std::isfinite(replay_time) &&
                     std::abs(replay_time - double(count) / s.fps) <= 1e-6 &&
                     std::isfinite(camera.horizontal_fov) && camera.horizontal_fov > 1 &&
                     camera.horizontal_fov < 179 && count < s.max_frames;
        for (unsigned i = 0; i < 3; ++i)
            valid = valid && std::isfinite(camera.position[i]) && std::isfinite(camera.angles[i]);
        if (!valid) {
            wchar_t detail[256]{};
            std::swprintf(detail, 256,
                L"Camera-only frame %llu: phase %.9f s, expected %.9f s, FOV %.6f. Missing or invalid fixed-step sample.",
                static_cast<unsigned long long>(count), replay_time, double(count) / s.fps,
                camera.horizontal_fov);
            fail(s, E_FAIL, detail);
            return;
        }
        const double time = double(count) / s.fps;
        s.camera_trace.push_back({count, time, replay_time, camera, time});
        if (!count)
            s.first_qpc.store(now_qpc(), std::memory_order_release);
        s.duration.store((count + 1) * 10000000ull / s.fps, std::memory_order_relaxed);
        s.written.store(count + 1, std::memory_order_release);
        if (count + 1 == s.max_frames)
            request_stop(s, false);
        notify_one_locked(s);
        return;
    }
    if (gpu.swapchain != swapchain || gpu.device != device || desc.Width != gpu.description.Width ||
        desc.Height != gpu.description.Height || desc.Format != gpu.description.Format ||
        desc.SampleDesc.Count != gpu.description.SampleDesc.Count) {
        fail(s, E_FAIL,
             L"The game resolution, swapchain or color format changed during recording.");
        return;
    }
    auto* timing = s.capture_trace.begin(s.max_frames != 0, replay_time, capture_entry,
                                         static_cast<unsigned>(gpu.submitted - gpu.drained));
    struct TimingScope {
        CaptureTrace::Sample* sample;
        ~TimingScope() {
            if (sample)
                sample->end = now_qpc();
        }
    } timing_scope{timing};
    const bool fixed_backpressure = s.fixed_step;
    for (unsigned copies = 0; copies < 1 && gpu.drained != gpu.submitted; ++copies) {
        const auto write = s.produced.load(std::memory_order_relaxed);
        if (write - s.consumed.load(std::memory_order_acquire) >= kSlots) {
            if (!fixed_backpressure)
                break;
            const auto writer_progress = [&s] {
                return s.consumed.load(std::memory_order_acquire) +
                       s.pipe_writes.load(std::memory_order_acquire);
            };
            QueueRoomWatch watch(GetTickCount64(), writer_progress());
            bool healthy = true;
            while (s.produced.load(std::memory_order_relaxed) -
                       s.consumed.load(std::memory_order_acquire) >=
                   kSlots) {
                if (s.stopping.load(std::memory_order_acquire) ||
                    !s.ready.load(std::memory_order_acquire) ||
                    FAILED(s.error.load(std::memory_order_relaxed)) ||
                    watch.stalled(GetTickCount64(), writer_progress())) {
                    healthy = false;
                    break;
                }
                std::unique_lock<std::mutex> lock(s.wait_mutex);
                s.wake.wait_for(lock, std::chrono::milliseconds(2));
            }
            if (!healthy) {
                if (!s.stopping.load(std::memory_order_acquire) &&
                    s.ready.load(std::memory_order_acquire) &&
                    !FAILED(s.error.load(std::memory_order_relaxed))) {
                    fail(s, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                         L"The video writer stopped making progress for 10 seconds. "
                         L"Recording stopped without skipping a frame. Check that the "
                         L"export drive has space and is not busy.");
                }
                return;
            }
            if (s.produced.load(std::memory_order_relaxed) -
                    s.consumed.load(std::memory_order_acquire) >=
                kSlots)
                break;
        }
        auto& slot = gpu.slots[gpu.drained % kSlots];
        if (s.depth_enabled && !slot.depth_ready) {
            auto result = gpu.depth_queue.poll(context, slot.depth);
            if (fixed_backpressure && result == depth::ReadbackResult::pending) {
                const auto deadline = GetTickCount64() + 3000;
                while (result == depth::ReadbackResult::pending && !s.stopping.load() &&
                       !s.cancel.load() && SUCCEEDED(s.error.load()) &&
                       GetTickCount64() < deadline) {
                    Sleep(1);
                    result = gpu.depth_queue.poll(context, slot.depth);
                }
            }
            if (result == depth::ReadbackResult::pending)
                break;
            if (result != depth::ReadbackResult::ready) {
                const auto readback_error = static_cast<HRESULT>(gpu.depth_queue.error());
                const auto error = FAILED(readback_error) ? readback_error : E_FAIL;
                wchar_t detail[192]{}, message[256]{};
                MultiByteToWideChar(CP_UTF8, 0, gpu.depth_queue.diagnostic(), -1, detail, 192);
                std::swprintf(
                    message, 256,
                    L"Depth readback failed: %ls (result=%d, HRESULT=0x%08lX). Recording stopped.",
                    detail, static_cast<int>(result), static_cast<unsigned long>(error));
                fail(s, error, message);
                return;
            }
            if (slot.depth.frame.sample != gpu.drained) {
                wchar_t message[192]{};
                std::swprintf(
                    message, 192,
                    L"Depth/color frame mismatch: expected sample %llu, received %llu. Recording stopped.",
                    static_cast<unsigned long long>(gpu.drained),
                    static_cast<unsigned long long>(slot.depth.frame.sample));
                fail(s, HRESULT_FROM_WIN32(ERROR_INVALID_DATA), message);
                return;
            }
            slot.depth_ready = true;
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        hr = context->Map(slot.staging.p, 0, D3D11_MAP_READ,
                          fixed_backpressure ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
            break;
        if (FAILED(hr)) {
            dx11::device_sentinel().check_result(hr, device, "video_readback_map");
            fail(s, hr, L"DirectX 11 video readback failed; recording stopped.");
            return;
        }
        auto& frame = s.cpu[write % kSlots];
        const auto row_bytes = std::size_t(s.width) * 4;
        if (mapped.RowPitch < row_bytes || !mapped.pData) {
            context->Unmap(slot.staging.p, 0);
            fail(s, E_FAIL, L"DirectX 11 returned an invalid video row stride.");
            return;
        }
        if (mapped.RowPitch == row_bytes) {
            std::memcpy(frame.pixels.data(), mapped.pData, row_bytes * s.height);
        } else {
            for (std::uint32_t row = 0; row < s.height; ++row)
                std::memcpy(frame.pixels.data() + row * row_bytes,
                            static_cast<const std::uint8_t*>(mapped.pData) +
                                std::size_t(row) * mapped.RowPitch,
                            row_bytes);
        }
        context->Unmap(slot.staging.p, 0);
        frame.pts = slot.pts;
        frame.stamp = slot.stamp;
        if (s.depth_enabled) {
            frame.depth = std::move(slot.depth);
            slot.depth_ready = false;
        }
        if (s.aov_needs_hdr_tap()) {
            frame.hdr = std::move(slot.hdr);
            slot.hdr = {};
        }
        if (s.aov_needs_crypto()) {
            frame.crypto = std::move(slot.crypto);
            slot.crypto = {};
        }
        s.produced.store(write + 1, std::memory_order_release);
        s.capture_produced.fetch_add(1, std::memory_order_relaxed);
        ++gpu.drained;
        s.gpu_pending.store(gpu.submitted - gpu.drained, std::memory_order_release);
        notify_one_locked(s);
    }
    if (s.stopping.load(std::memory_order_acquire))
        return;
    if (timing)
        timing->readback = now_qpc();
    if (!frame_admission_open(s.capture_submitted.load(std::memory_order_relaxed), s.max_frames)) {
        request_stop(s, false);
        return;
    }
    if ((s.depth_enabled || s.shot_only) && (!std::isfinite(replay_time) || replay_time < 0)) {
        // A prepared recording starts before its shot plays. Pre-roll frames
        // have no replay time and cannot be paired with depth or aligned with
        // the other layer takes; skip them instead of failing the take. The
        // first encoded frame is the first authored one.
        s.capture_preplay.fetch_add(1, std::memory_order_relaxed);
        const auto skips = s.depth_skips.fetch_add(1, std::memory_order_relaxed) + 1;
        s.depth_last_replay.store(replay_time, std::memory_order_relaxed);
        if (skips == 1)
            s.depth_skip_since.store(GetTickCount64(), std::memory_order_relaxed);
        const auto since = s.depth_skip_since.load(std::memory_order_relaxed);
        if (since && GetTickCount64() - since > 10000 &&
            !s.written.load(std::memory_order_relaxed)) {
            wchar_t message[256]{};
            std::swprintf(
                message, 256,
                L"The shot never started; %llu pre-play frames were skipped (last replay time %.3f).",
                static_cast<unsigned long long>(skips), double(replay_time));
            fail(s, HRESULT_FROM_WIN32(ERROR_TIMEOUT), message);
        }
        return;
    }
    // A take that plays an authored path holds the camera at that path's end
    // while the recorder is still open. Those clamped frames are the same
    // authored instant, so they must be dropped for every path take, not only
    // for the paired depth and POV/bone takes: otherwise each exported video
    // ends with however many seconds of still frame the hold lasted.
    const bool path_take = gPathPlaying.load(std::memory_order_relaxed) ||
                           gPathCompleted.load(std::memory_order_relaxed);
    if (s.depth_enabled || s.shot_only || path_take) {
        const auto previous = s.shot_last_replay.load(std::memory_order_relaxed);
        const bool completed = gPathCompleted.load(std::memory_order_relaxed);
        bool phase_ok =
            !completed &&
            capture_video_phase(previous, replay_time, s.fixed_step, native_clock, completed);
        // At high motion-blur shutter rates (e.g. 960 Hz), float curtime can repeat
        // across two adjacent sub-frames even though CMovieRecorder stepped cleanly.
        // Do not drop that sub-frame if movie_frame advanced to the exact next step,
        // otherwise close_sub_frame sees last.movie_frame != first + steps - 1 and
        // marks the take audio_partial = "missing movie PCM sample".
        if (!phase_ok && !completed && s.fixed_step && s.shutter.active() && native_clock &&
            std::isfinite(replay_time) && replay_time >= 0 && replay_time == previous) {
            MovieAudioSample cur_audio{};
            if (movie_audio_sample(cur_audio) && cur_audio.take != 0) {
                if (gpu.sub.index > 0 && gpu.sub.has_audio_first) {
                    phase_ok =
                        cur_audio.take == gpu.sub.audio_first.take &&
                        cur_audio.movie_frame == gpu.sub.audio_first.movie_frame + gpu.sub.index;
                } else if (gpu.last_shutter_movie_take == cur_audio.take &&
                           cur_audio.movie_frame == gpu.last_shutter_movie_frame + 1) {
                    phase_ok = true;
                }
            }
        }
        if (!phase_ok) {
            if (completed && s.shutter.active() && gpu.sub.index > 0)
                finish_open_sub_frame(s, device, context);
            if (timing)
                timing->outcome = CaptureTrace::repeated_phase;
            return;
        }
        s.shot_last_replay.store(replay_time, std::memory_order_relaxed);
    }
    if (s.shutter.active()) {
        capture_sub_frame(s, device, context, backbuffer.p, desc, scene, replay_time, native_clock,
                          timing, hdr_gpu);
        return;
    }

    const auto now = now_qpc();
    std::uint64_t pts = 0, missed = 0;
    if (s.fixed_step) {
        pts = std::uint64_t(gpu.submitted) * 10000000ull / std::max<std::uint32_t>(1, s.fps);
        std::uint64_t zero = 0;
        s.first_qpc.compare_exchange_strong(zero, now, std::memory_order_release);
    } else {
        if (!gpu.cadence.sample(now, pts, missed)) {
            if (timing)
                timing->outcome = CaptureTrace::cadence_wait;
            return;
        }
        s.first_qpc.store(gpu.cadence.start, std::memory_order_release);
    }
    if (timing)
        timing->missed = missed;
    s.dropped.fetch_add(missed, std::memory_order_relaxed);
    if (gpu.submitted - gpu.drained >= kSlots) {
        if (timing)
            timing->outcome = CaptureTrace::queue_full;
        if (s.fixed_step) {
            fail(s, HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                 L"Frame-accurate export could not capture every frame. Recording stopped.");
            return;
        }
        s.capture_dropped.fetch_add(1, std::memory_order_relaxed);
        s.dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    auto& slot = gpu.slots[gpu.submitted % kSlots];
    if (s.depth_enabled && enqueue_depth(s, device, context, scene, replay_time) != DepthStep::queued)
        return;
    if (s.aov_needs_hdr_tap()) {
        // Mirror aov_needs_crypto() M1 warmup: on non-shot_only live recordings,
        // Present #0 is where hdr_tap::set_armed(true) first fires, so allow up
        // to 2 warmup presents before failing closed on a missing HDR frame.
        if (gpu.submitted == 0 && !s.shot_only && (!hdr || hdr->rgba16f.empty()) &&
            s.hdr_warmup_skipped < 2u) {
            ++s.hdr_warmup_skipped;
            return;
        }
        if (!hdr || hdr->rgba16f.empty()) {
            fail(s, E_FAIL,
                 L"Pre-tonemap HDR tap missed or failed scene-linear proof; recording stopped "
                 L"rather than substituting SDR.");
            return;
        }
        slot.hdr = std::move(*hdr);
    }
    if (s.aov_needs_crypto()) {
        // M1: On non-shot_only live recordings, Frame 0's Present is where hooks are
        // first armed, so skip submitting Frame 0 cleanly instead of failing closed.
        if (gpu.submitted == 0 && !s.shot_only &&
            (!crypto_frame || (!crypto_frame->overflow && !crypto_frame->valid()))) {
            return;
        }
        if (!crypto_frame || crypto_frame->overflow || !crypto_frame->valid()) {
            fail(s, E_FAIL,
                 (crypto_frame && crypto_frame->overflow)
                     ? L"Cryptomatte ID limit (65,536) exceeded; recording stopped fail-closed."
                     : L"Cryptomatte frame was not produced; recording stopped rather than writing blank IDs.");
            return;
        }
        slot.crypto = std::move(*crypto_frame);
    }
    copy_backbuffer(context, slot, backbuffer.p, desc);
    if (timing)
        timing->outcome = CaptureTrace::admitted;
    slot.stamp = {replay_time, native_clock};
    if (s.fixed_step)
        movie_audio_sample(slot.stamp.audio);
    if (s.camera_enabled && native_clock) {
        std::lock_guard<std::mutex> lock(gCameraMutex);
        slot.stamp.has_camera = gCameraValid && std::abs(gCameraPhase - replay_time) < 1e-9;
        slot.stamp.camera = gCamera;
    }
    submit_frame(s, slot, pts);
}
void reset_resources() noexcept {
    if (gpu.owner) {
        ProducerScope producer(*gpu.owner);
        if (producer.admitted() &&
            (!gpu.owner->stopping.load(std::memory_order_acquire) ||
             gpu.submitted != gpu.drained)) {
            fail(*gpu.owner, DXGI_ERROR_MODE_CHANGE_IN_PROGRESS,
                 L"Recording stopped because the Deadlock window resized or reset mid-take.");
            request_stop(*gpu.owner, false);
            gpu.owner->dropped.fetch_add(gpu.owner->gpu_pending.exchange(0));
        }
    }
    gpu.clear();
}
void shutdown() noexcept {
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(control_mutex);
        gStartError.store(L"", std::memory_order_release);
        if (current && !current->done.load()) {
            current->closing_at.store(GetTickCount64(), std::memory_order_release);
            request_stop(*current, false);
        }
        if (encoder_thread)
            worker = std::move(*encoder_thread);
    }
    if (worker.joinable())
        worker.join();
}
}
