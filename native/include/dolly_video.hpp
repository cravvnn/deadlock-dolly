#pragma once
#include <cstdint>

struct IDXGISwapChain;
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct ID3D11ShaderResourceView;
namespace dolly::depth {
struct SceneFrame;
}
namespace dolly::hdr_tap {
struct CapturedFrame;
struct GpuTapView;
}
namespace dolly::crypto {
struct CapturedFrame;
}

namespace dolly::video {
inline constexpr std::uint32_t kMaxFrames = 1000000u;
enum class State : std::uint32_t {
    idle = 0,
    starting = 1,
    recording = 2,
    finalizing = 3,
    completed = 4,
    cancelled = 5,
    failed = 6
};
enum class Encoder : std::uint32_t { media_foundation = 0, ffmpeg = 1 };
// Codec identifiers are part of the Python<->native wire protocol; keep the
// numeric values stable. auto_select resolves to hardware H.264 when possible.
enum class Codec : std::uint32_t {
    auto_select = 0,
    h264_nvenc = 1,
    hevc_nvenc = 2,
    h264_mf = 3,
    libx264 = 4,
    libx265 = 5,
    h264_qsv = 6,
    hevc_qsv = 7,
    h264_amf = 8,
    hevc_amf = 9,
    lossless = 10
};
enum class Plate : std::uint8_t {
    Unspecified = 0,
    Color = 1,
    World = 2,
    Players = 3,
    EffectsBlack = 4,
    EffectsWhite = 5,
    Depth = 6,
};
struct Options {
    const wchar_t* path = nullptr;
    const wchar_t* ffmpeg = nullptr;
    std::uint32_t fps = 60;
    std::uint32_t bitrate = 20000000;
    std::uint32_t quality = 0;
    std::uint32_t preset = 0;
    Encoder encoder = Encoder::media_foundation;
    Codec codec = Codec::auto_select;
    bool fixed_step = false;
    Plate plate = Plate::Unspecified;
    bool clean_world_plate = false;
    bool depth = false;
    bool depth_exr = false;
    // Capture only frames that carry a replay time. Layered recordings use
    // this so the color and every layer video contain exactly the authored
    // shot range and stay aligned frame for frame. The depth master already
    // skips frames without a replay time.
    bool shot_only = false;
    bool white_clear = false;
    bool camera_track = false;
    bool camera_only = false;
    std::uint32_t max_frames = 0;
    std::uint32_t shutter_samples = 1;
    float shutter_angle_deg = 180.0f;
    std::uint32_t shutter_profile = 0;   // 0=Box, 1=Trapezoid, 2=Bell
    bool shutter_centered = false;
    bool shutter_linear = false;
    std::uint32_t odt_mode = 0;          // 0=DeadlockMatch, 1=AgX, 2=ACES, 3=CustomLut
    std::uint32_t lut_shaper = 0;        // 0=sRGB, 1=AgXLog, 2=ACEScct
    // Additive DLYAOV01 scene-linear HDR / AOV EXR options.
    std::uint32_t aov_mask = 0;
    std::uint32_t aov_flags = 0;
    std::uint32_t aov_tap_mode = 0;
    std::uint32_t aov_compression = 1;
    float aov_exposure_scale = 0.0f;
    std::uint32_t aov_tile_size = 0;
    std::uint32_t aov_crypto_ranks = 0;
    const wchar_t* aov_dir = nullptr;
};
struct Status {
    State state = State::idle;
    std::uint32_t width = 0, height = 0, fps = 0, error_code = 0;
    std::uint64_t frames_written = 0, frames_dropped = 0, duration_100ns = 0;
    std::uint64_t first_qpc = 0, qpc_frequency = 0;
    wchar_t error[256]{};
};
bool start(const Options& options) noexcept;
bool start(const wchar_t* path, std::uint32_t fps, std::uint32_t bitrate) noexcept;
void stop(bool cancel = false) noexcept;
Status status() noexcept;
// Lock-free snapshot of the recorder's current lifecycle state for per-frame
// render/view callbacks that do not need dimensions, counts or error text.
State current_state() noexcept;
bool wants_depth() noexcept;
bool wants_hdr_tap() noexcept;
std::uint32_t hdr_tap_mode() noexcept;
bool hdr_tap_require_proof() noexcept;
bool wants_crypto() noexcept;
std::uint32_t crypto_mask() noexcept;
void aov_exr_counts(std::uint64_t& written, std::uint64_t& failed) noexcept;
bool wants_white_clear() noexcept;
bool wants_shot_only() noexcept;
bool wants_fixed_step() noexcept;
std::uint32_t fixed_step_fps() noexcept;
struct ShutterPlan {
    std::uint32_t samples = 1, sub_steps = 1, sharp = 0;
};
ShutterPlan shutter_plan() noexcept;
bool shutter_accumulating() noexcept;
bool shutter_linear_active() noexcept;
using ResolveHook = void (*)(ID3D11Device* device, ID3D11DeviceContext* context,
                             ID3D11Texture2D* resolved, double phase, std::uint64_t output_frame);
void set_resolve_hook(ResolveHook hook) noexcept;
using LutProviderHook = bool (*)(ID3D11Device* device, ID3D11ShaderResourceView*& out_srv,
                                 std::uint32_t& out_size, float out_min[3],
                                 float out_max[3]) noexcept;
void set_lut_provider_hook(LutProviderHook hook) noexcept;
double learned_capture_rate(bool depth, bool depth_exr) noexcept;
Plate current_plate() noexcept;
bool clean_world_plate() noexcept;
constexpr bool post_fx_allowed_on(Plate plate, bool clean_world) noexcept {
    return plate == Plate::Unspecified || plate == Plate::Color ||
           (plate == Plate::World && !clean_world);
}
bool post_fx_allowed() noexcept;

void capture(IDXGISwapChain* swapchain, ID3D11Device* device, ID3D11DeviceContext* context,
             const depth::SceneFrame* scene = nullptr, double replay_time = -1,
             bool native_clock = false, hdr_tap::CapturedFrame* hdr = nullptr,
             crypto::CapturedFrame* crypto = nullptr,
             const hdr_tap::GpuTapView* hdr_gpu = nullptr) noexcept;
bool present_should_capture(State state, bool editor_focused) noexcept;
struct CameraSample {
    double position[3]{}, angles[3]{};
    double horizontal_fov = 0;
};
bool path_replay_time(double& seconds) noexcept;
// Bridge-side publication of that clock (called from the native view hook),
// with the camera the hook applied for the same phase when one is known.
void publish_path_replay_time(bool playing, double phase, bool completed = false,
                              const CameraSample* camera = nullptr) noexcept;
void reset_resources() noexcept;
void shutdown() noexcept;
}
