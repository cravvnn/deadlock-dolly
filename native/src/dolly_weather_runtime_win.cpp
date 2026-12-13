#include "dolly_weather_runtime.hpp"

#include "dolly_atmosphere_dx11.hpp"
#include "dolly_depth_scene.hpp"
#include "dolly_env_render_dx11.hpp"
#include "dolly_lens_rain_dx11.hpp"
#include "dolly_lens_rain_runtime.hpp"
#include "dolly_map_grid.hpp"
#include "dolly_precip_dx11.hpp"
#include "dolly_seqlock_win.hpp"
#include "dolly_video.hpp"
#include "dolly_weather_state.hpp"
#include "dolly_weather_view_dx11.hpp"
#include "dolly_wind_fluid_dx11.hpp"

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace dolly::weather_runtime {
using Microsoft::WRL::ComPtr;

namespace {

// ---- editor block (worker -> Present) ----
std::shared_ptr<const weather::Wire> gBlock;
std::atomic<float> gDofFocusDistance{0.0f};
std::atomic<float> gDofStrength{0.0f};
// The shot's atmosphere (fog layer and sky swap): drawn with the weather or on its own.
std::shared_ptr<const atmosphere::Wire> gAtmoBlock;
std::shared_ptr<const atmosphere::WireExt> gAtmoExtBlock;

void apply_atmo_ext(atmosphere::Settings& out) noexcept {
    const auto ext = std::atomic_load(&gAtmoExtBlock);
    if (ext)
        atmosphere::decode_ext(*ext, out.sky_tint);
}
// ---- hero trails (bridge worker + view thread -> Present) ----
std::shared_ptr<const weather::trails::Wire> gTrailsBlock;
// This replay's hero track store: filled while the replay plays (the view thread), saved by
// the bridge worker, drawn from by Present. Cells are written once, so a frame depends only
// on its time.
struct TrackStore {
    std::string path; // the store file (empty: no replay open)
    weather::trails::Store store;
    // Bumped whenever cells change anywhere but at a hero's newest end (a load, a cell filled
    // in behind others): Present then rebuilds every segment instead of adding the new ones.
    std::uint64_t generation = 1;
    // Cells added at a hero's newest end since this generation: (slot, grid).
    std::vector<std::pair<std::uint32_t, std::int32_t>> journal;
    bool dirty = false;
    std::chrono::steady_clock::time_point changed; // when cells or seen time were last added
    // The previous playing frame, to fill the cells between it and this one.
    double prev_time = -1.0;
    std::vector<std::pair<std::uint32_t, std::array<float, 3>>> prev;
    std::string replay;   // the replay the store belongs to (its file name, no extension)
    // The replay reader's file beside the store (<store>.replay) and its write time when
    // adopted (0: none yet).
    std::filesystem::file_time_type adopted{};
    std::string playing;  // the replay the game has loaded, as last published
};

// A replay's file name without folders or extension, lower case ("139468139").
std::string replay_stem(const char* name) {
    std::string s = name ? name : "";
    const auto slash = s.find_last_of("/\\");
    if (slash != std::string::npos)
        s = s.substr(slash + 1);
    if (s.size() > 4) {
        std::string tail = s.substr(s.size() - 4);
        for (auto& c : tail)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (tail == ".dem")
            s.resize(s.size() - 4);
    }
    for (auto& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The open store belongs to the replay the game is playing.
bool store_matches(const TrackStore& t) {
    return !t.path.empty() && !t.replay.empty() && t.replay == t.playing;
}
std::mutex gTrailsMutex;
TrackStore gTracks;
std::atomic<bool> gTracksOn{false};

// ---- replay clock (view thread -> Present) ----
std::atomic<double> gReplayTime{-1.0};
std::atomic<double> gTickInterval{1.0 / 64.0};
std::atomic<bool> gPlaying{false};
std::atomic<bool> gSeeking{false};
// The heroes seen by the same view as the clock, kept with that clock's time so a frame
// never pairs one replay time with another time's positions.
struct Heroes {
    double time = -1.0;
    uint32_t count = 0;
    float origin[env::kMaxFluidBodies][3]{};
};
std::mutex gHeroesMutex;
Heroes gHeroes;
// Hero wake radius (world units): a little wider than a hero's capsule.
constexpr float kHeroWakeRadius = 56.0f;

// ---- Stage plumes (game thread writes, Present thread reads) ----
std::mutex gEmittersMutex;
std::array<env::DirectionalEmitter, env::kMaxFluidEmitters> gEmitters{};
std::atomic<uint32_t> gEmitterCount{0};

// ---- Localized fog volumes & scatter lights (L3-11) ----
std::mutex gFogVolumesMutex;
std::array<fog::FogVolume, fog::kMaxFogVolumes> gFogVolumes{};
std::atomic<uint32_t> gFogVolumeCount{0};
std::array<fog::StageLightScatter, fog::kMaxFogScatterLights> gFogScatterLights{};
std::atomic<uint32_t> gFogScatterLightCount{0};

// ---- Present-thread state ----
std::filesystem::path cache_directory();
void set_status(const char* text) noexcept;

// GPU timing for the weather pass, for evidence-based tuning. Active only while
// <cache>/profile exists (checked every 2 s). Queries are read a few frames later
// without flushing or waiting, so profiling never stalls the game.
// Development-only: while <cache>/snap exists, write the back buffer as composited by the
// weather pass (before ReShade, capture and the UI) 2 s after each new weather block, as a
// BMP beside the status log. It shows exactly what the GPU produced, unlike desktop capture.
// A test script can also ask for one frame by name: write a label (letters, digits, '-'
// and '_') into <cache>/snap-now; the next weather frame is saved as snap-<label>.bmp and
// the request file is removed, so frames can be taken at a paused replay tick on demand.
struct Snapshot {
    uint32_t block = 0;
    ULONGLONG due = 0;
    int written = 0;
    ULONGLONG polled = 0;
};
Snapshot gSnap;

bool write_snapshot(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* back_buffer,
                    const std::filesystem::path& path);

void maybe_snapshot(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* back_buffer,
                    uint32_t block) noexcept {
    try {
        const ULONGLONG now = GetTickCount64();
        if (now - gSnap.polled >= 250) {
            gSnap.polled = now;
            const auto dir = cache_directory();
            std::error_code ec;
            const auto request = dir / L"snap-now";
            if (!dir.empty() && std::filesystem::exists(request, ec)) {
                std::string label;
                if (FILE* f = _wfopen(request.c_str(), L"rb")) {
                    char text[64]{};
                    const size_t n = std::fread(text, 1, sizeof(text) - 1, f);
                    std::fclose(f);
                    for (size_t i = 0; i < n; ++i) {
                        const char c = text[i];
                        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_')
                            label += c;
                    }
                }
                if (label.empty())
                    label = "now";
                std::filesystem::remove(request, ec);
                if (write_snapshot(device, ctx, back_buffer, dir / ("snap-" + label + ".bmp"))) {
                    // The replay time each frame was drawn at, so a script can tell a running
                    // weather clock from a frozen one.
                    if (FILE* f = _wfopen((dir / L"snaps.txt").c_str(), L"ab")) {
                        std::fprintf(f, "%s time %.4f playing %d\n", label.c_str(),
                                     gReplayTime.load(std::memory_order_relaxed),
                                     gPlaying.load(std::memory_order_relaxed) ? 1 : 0);
                        std::fclose(f);
                    }
                }
            }
        }
        if (gSnap.written >= 8)
            return;
        if (block != gSnap.block) {
            gSnap.block = block;
            gSnap.due = now + 2000;
            return;
        }
        if (!gSnap.due || now < gSnap.due)
            return;
        gSnap.due = 0;
        const auto dir = cache_directory();
        std::error_code ec;
        if (dir.empty() || !std::filesystem::exists(dir / L"snap", ec))
            return;
        char name[64];
        std::snprintf(name, sizeof(name), "snap-%d-block%u.bmp", gSnap.written, block);
        if (write_snapshot(device, ctx, back_buffer, dir / name))
            ++gSnap.written;
    } catch (...) {
    }
}

bool write_snapshot(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* back_buffer,
                    const std::filesystem::path& path) {
    bool ok = false;
    try {
        D3D11_TEXTURE2D_DESC d{};
        back_buffer->GetDesc(&d);
        const bool bgra =
            d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        const bool rgba =
            d.Format == DXGI_FORMAT_R8G8B8A8_UNORM || d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        if (!bgra && !rgba)
            return false;
        D3D11_TEXTURE2D_DESC sd = d;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sd.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&sd, nullptr, &staging)))
            return false;
        ctx->CopyResource(staging.Get(), back_buffer);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
            return false;
        if (FILE* f = _wfopen(path.c_str(), L"wb")) {
            const uint32_t row = d.Width * 4, image = row * d.Height;
            unsigned char header[54]{};
            header[0] = 'B';
            header[1] = 'M';
            const uint32_t file_size = 54 + image, offset = 54, info = 40;
            const int32_t w = static_cast<int32_t>(d.Width), h = -static_cast<int32_t>(d.Height);
            const uint16_t planes = 1, bits = 32;
            std::memcpy(header + 2, &file_size, 4);
            std::memcpy(header + 10, &offset, 4);
            std::memcpy(header + 14, &info, 4);
            std::memcpy(header + 18, &w, 4);
            std::memcpy(header + 22, &h, 4); // negative: rows stored top-down
            std::memcpy(header + 26, &planes, 2);
            std::memcpy(header + 28, &bits, 2);
            std::memcpy(header + 34, &image, 4);
            std::fwrite(header, 1, sizeof(header), f);
            std::vector<unsigned char> line(row);
            for (UINT y = 0; y < d.Height; ++y) {
                const auto* src =
                    static_cast<const unsigned char*>(m.pData) + std::size_t(y) * m.RowPitch;
                for (UINT x = 0; x < d.Width; ++x) {
                    line[x * 4 + 0] = src[x * 4 + (bgra ? 0 : 2)];
                    line[x * 4 + 1] = src[x * 4 + 1];
                    line[x * 4 + 2] = src[x * 4 + (bgra ? 2 : 0)];
                    line[x * 4 + 3] = 255;
                }
                std::fwrite(line.data(), 1, row, f);
            }
            std::fclose(f);
            ok = true;
        }
        ctx->Unmap(staging.Get(), 0);
    } catch (...) {
    }
    return ok;
}

class GpuProfiler {
public:
    static constexpr int kMarks = 6; // start, copies, view, fluid, atmosphere, precipitation
    void initialize(ID3D11Device* device) noexcept {
        D3D11_QUERY_DESC dj{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        D3D11_QUERY_DESC ts{D3D11_QUERY_TIMESTAMP, 0};
        for (auto& slot : slots_) {
            if (FAILED(device->CreateQuery(&dj, &slot.disjoint)))
                return;
            for (auto& stamp : slot.stamps)
                if (FAILED(device->CreateQuery(&ts, &stamp)))
                    return;
        }
        ready_ = true;
    }
    void begin(ID3D11DeviceContext* ctx, uint32_t width, uint32_t height) noexcept {
        current_ = -1;
        if (!ready_)
            return;
        refresh_enabled();
        collect_all(ctx);
        report(width, height);
        if (!enabled_)
            return;
        const int index = static_cast<int>(next_ % slots_.size());
        if (slots_[index].pending)
            return; // the GPU has not finished that frame yet; skip timing this one
        current_ = index;
        ++next_;
        slots_[index].marks = 0;
        ctx->Begin(slots_[index].disjoint.Get());
        mark(ctx);
    }
    void mark(ID3D11DeviceContext* ctx) noexcept {
        if (current_ < 0)
            return;
        Slot& slot = slots_[current_];
        if (slot.marks < kMarks)
            ctx->End(slot.stamps[slot.marks++].Get());
    }
    void end(ID3D11DeviceContext* ctx) noexcept {
        if (current_ < 0)
            return;
        Slot& slot = slots_[current_];
        ctx->End(slot.disjoint.Get());
        slot.pending = slot.marks == kMarks;
        current_ = -1;
    }

private:
    struct Slot {
        ComPtr<ID3D11Query> disjoint;
        std::array<ComPtr<ID3D11Query>, kMarks> stamps;
        int marks = 0;
        bool pending = false;
    };
    void refresh_enabled() noexcept {
        const ULONGLONG now = GetTickCount64();
        if (now - checked_ < 2000)
            return;
        checked_ = now;
        std::error_code ec;
        const auto dir = cache_directory();
        enabled_ = !dir.empty() && std::filesystem::exists(dir / L"profile", ec);
    }
    void collect_all(ID3D11DeviceContext* ctx) noexcept {
        for (auto& slot : slots_) {
            if (!slot.pending)
                continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            if (ctx->GetData(slot.disjoint.Get(), &dj, sizeof(dj),
                             D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
                continue;
            UINT64 t[kMarks]{};
            bool all = true;
            for (int i = 0; i < kMarks && all; ++i)
                all = ctx->GetData(slot.stamps[i].Get(), &t[i], sizeof(t[i]),
                                   D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            if (!all)
                continue;
            slot.pending = false;
            if (dj.Disjoint || !dj.Frequency)
                continue;
            for (int i = 0; i + 1 < kMarks; ++i)
                sum_[i] += static_cast<double>(t[i + 1] - t[i]) * 1000.0 /
                           static_cast<double>(dj.Frequency);
            ++frames_;
        }
    }
    void report(uint32_t width, uint32_t height) noexcept {
        const ULONGLONG now = GetTickCount64();
        if (!since_)
            since_ = now;
        if (now - since_ < 3000)
            return;
        since_ = now;
        if (!frames_)
            return;
        const double n = frames_;
        char text[256];
        std::snprintf(
            text, sizeof(text),
            "weather GPU ms (avg of %u frames, %ux%u): copies %.3f, view %.3f, fluid %.3f, "
            "atmosphere %.3f, precipitation %.3f, total %.3f",
            frames_, width, height, sum_[0] / n, sum_[1] / n, sum_[2] / n, sum_[3] / n, sum_[4] / n,
            (sum_[0] + sum_[1] + sum_[2] + sum_[3] + sum_[4]) / n);
        set_status(text);
        for (double& v : sum_)
            v = 0.0;
        frames_ = 0;
    }
    std::array<Slot, 4> slots_;
    double sum_[kMarks - 1]{};
    uint32_t frames_ = 0, next_ = 0;
    int current_ = -1;
    bool ready_ = false, enabled_ = false;
    ULONGLONG checked_ = 0, since_ = 0;
};

// A sky image read or built off the Present thread (files can take a while to decode).
struct LoadedSky {
    bool ok = false;
    bool cube = false;
    bool hdr = false;
    atmosphere::Cube cube_data;
    atmosphere::Image image;
    atmosphere::PackedPanorama packed;
    std::string error;
};
struct SkyLoad {
    std::string key;
    std::future<LoadedSky> result;
};

struct Gpu {
    ID3D11Device* device = nullptr; // identity only; resources hold their own references
    // The view builder and atmosphere passes need no shader prep or map grid, so the fog
    // layer and sky swap also draw with the weather Off.
    bool base_ready = false;
    bool weather_ready = false;
    atmosphere::RendererDX11 atmo;
    std::string sky_key;  // the sky uploaded to `atmo` ("" none)
    std::string sky_failed; // a sky whose load failed, retried after sky_retry
    ULONGLONG sky_retry = 0;
    std::unique_ptr<SkyLoad> sky_load;
    env::WindFluidSolverDX11 solver;
    env::EnvRendererDX11 env;
    env::PrecipitationRendererDX11 precip;
    env::GpuViewBuilderDX11 view;
    ComPtr<ID3D11Texture2D> color;
    ComPtr<ID3D11ShaderResourceView> color_srv;
    D3D11_TEXTURE2D_DESC color_desc{};
    ComPtr<ID3D11Texture2D> depth;
    ComPtr<ID3D11ShaderResourceView> depth_srv;
    D3D11_TEXTURE2D_DESC depth_desc{};
    // A frozen secondary view's own copies (RenderOptions::freeze_simulation), so a preview
    // at another size never reallocates the main viewport's.
    ComPtr<ID3D11Texture2D> pip_color;
    ComPtr<ID3D11ShaderResourceView> pip_color_srv;
    D3D11_TEXTURE2D_DESC pip_color_desc{};
    ComPtr<ID3D11Texture2D> pip_depth;
    ComPtr<ID3D11ShaderResourceView> pip_depth_srv;
    D3D11_TEXTURE2D_DESC pip_depth_desc{};
    // The track store, its generation and window whose segments are uploaded, and how much
    // of the store's journal of new cells has been added since.
    std::string trails_path;
    std::uint64_t trails_generation = 0;
    double trails_start = -1.0, trails_end = -1.0;
    std::size_t trails_journal = 0;
    std::string grid_map;                              // map whose grid is uploaded to the solver
    std::shared_ptr<const map_grid::MapGrid> grid_cpu; // the same grid, for CPU queries
    // The drift potential uploaded to the coating, and what it was baked from.
    const map_grid::MapGrid* drift_grid = nullptr;
    const map_grid::MapGrid* reach_grid = nullptr; // the grid the wall-reach map is from
    int drift_direction = -1; // wind direction, whole degrees
    int drift_strength = -1;  // wind shaping, hundredths
    bool failed = false; // shader or resource creation failed for this device
    GpuProfiler profiler;
};
std::unique_ptr<Gpu> gGpu;
constexpr uint32_t kIdleReclaimFrames = 120;
uint32_t gIdleFrames = 0;

// The camera-preview PiP's full-resolution input copies (its own colour and
// depth, so a PiP capture never disturbs the main view's copies).
void reclaim_pip_copies() noexcept {
    if (!gGpu)
        return;
    gGpu->pip_color_srv.Reset();
    gGpu->pip_color.Reset();
    gGpu->pip_color_desc = {};
    gGpu->pip_depth_srv.Reset();
    gGpu->pip_depth.Reset();
    gGpu->pip_depth_desc = {};
}

// Reclaim GPU render targets, fluid ping-pong textures, and sky textures after
// sustained idle time when weather, atmosphere, wet ground and plumes are all
// off. Keeps `grid_cpu` so Stage Mode ground height queries stay available;
// surfaces re-allocate lazily with identical quality when re-enabled.
void reclaim_gpu_surfaces() noexcept {
    if (!gGpu)
        return;
    gGpu->atmo.shutdown();
    gGpu->sky_key.clear();
    gGpu->sky_failed.clear();
    gGpu->sky_load.reset();
    gGpu->solver.shutdown();
    gGpu->env.shutdown();
    gGpu->precip.shutdown();
    gGpu->view.shutdown();
    gGpu->color_srv.Reset();
    gGpu->color.Reset();
    gGpu->color_desc = {};
    gGpu->depth_srv.Reset();
    gGpu->depth.Reset();
    gGpu->depth_desc = {};
    reclaim_pip_copies();
    gGpu->trails_path.clear();
    gGpu->trails_generation = 0;
    gGpu->trails_start = -1.0;
    gGpu->trails_end = -1.0;
    gGpu->trails_journal = 0;
    gGpu->grid_map.clear();
    gGpu->drift_grid = nullptr;
    gGpu->reach_grid = nullptr;
    gGpu->drift_direction = -1;
    gGpu->drift_strength = -1;
    gGpu->base_ready = false;
    gGpu->weather_ready = false;
    gGpu->failed = false;
}

// The drift potential is baked at half the grid's resolution (44 u cells on Midtown): it
// says where and how much, the shader draws every edge from depth and noise.
constexpr uint32_t kDriftCells = 512;
// Wind speed (u/s) at which the wind's shaping of the drifts is full.
constexpr float kDriftFullWind = 400.0f;

// Rebakes the drift potential when the map or the steady wind changes. It depends only on
// the grid and the shot's settings, so every replay time and export sees the same drifts.
void ensure_drift(Gpu& gpu, const weather::Settings& settings) {
    if (!gpu.grid_cpu)
        return;
    float direction = std::fmod(settings.wind_direction, 360.0f);
    if (direction < 0.0f)
        direction += 360.0f;
    const int degrees = int(std::lround(direction)) % 360;
    const int strength =
        int(std::lround(std::clamp(settings.wind_speed / kDriftFullWind, 0.0f, 1.0f) * 100.0f));
    if (gpu.drift_grid == gpu.grid_cpu.get() && gpu.drift_direction == degrees &&
        gpu.drift_strength == strength)
        return;
    gpu.drift_grid = gpu.grid_cpu.get();
    gpu.drift_direction = degrees;
    gpu.drift_strength = strength;
    constexpr float kDegToRad = 3.14159265358979f / 180.0f;
    const auto drift = map_grid::bake_drift_potential(
        *gpu.grid_cpu, std::cos(float(degrees) * kDegToRad), std::sin(float(degrees) * kDegToRad),
        float(strength) / 100.0f, kDriftCells);
    if (drift.empty() || !gpu.env.set_drift_map(kDriftCells, drift.data()))
        gpu.env.set_drift_map(0, nullptr); // even cover rather than a stale map
}


// ---- map grid bake (background thread -> Present) ----
struct Bake {
    std::string map;
    std::future<std::shared_ptr<map_grid::MapGrid>> result;
};
// gBake, gFailedMap and gGridCache are shared by the Present thread (ensure_grid) and the
// editor poll thread (start_map_grid_prep, which starts the bake as soon as weather arrives).
std::mutex gBakeMutex;
std::unique_ptr<Bake> gBake;
std::string gFailedMap; // a map whose bake failed; not retried until it changes
// The last grid baked or loaded, kept for the process so a reclaim or a new device uploads
// it again without another load.
struct GridCache {
    std::string map;
    std::shared_ptr<map_grid::MapGrid> grid;
};
GridCache gGridCache;
std::string gBakedFrom; // VPK stem the last successful bake used (may be the fallback)
std::mutex gBakedFromMutex;

char gStatus[512] = "weather off";
std::mutex gStatusMutex;

std::filesystem::path cache_directory();

// The status line changes rarely; each change is appended to weather-status.log in
// the map-grid cache folder so a live session can be diagnosed afterwards.
void set_status(const char* text) noexcept {
    std::lock_guard<std::mutex> lock(gStatusMutex);
    if (std::strncmp(gStatus, text, sizeof(gStatus)) == 0)
        return;
    std::snprintf(gStatus, sizeof(gStatus), "%s", text);
    try {
        const auto dir = cache_directory();
        if (dir.empty())
            return;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (FILE* f = _wfopen((dir / L"weather-status.log").c_str(), L"ab")) {
            SYSTEMTIME t{};
            GetLocalTime(&t);
            std::fprintf(f, "%02u:%02u:%02u.%03u %s\r\n", t.wHour, t.wMinute, t.wSecond,
                         t.wMilliseconds, gStatus);
            std::fclose(f);
        }
    } catch (...) {
    }
}

std::filesystem::path game_directory() {
    wchar_t exe[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return {};
    // <game>/bin/win64/deadlock.exe
    return std::filesystem::path(exe).parent_path().parent_path().parent_path();
}

std::filesystem::path cache_directory() {
    wchar_t local[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return {};
    return std::filesystem::path(local) / L"DeadlockDolly" / L"map-grid";
}

std::shared_ptr<map_grid::MapGrid> bake_grid(std::string map) {
    const auto game = game_directory();
    const auto cache = cache_directory();
    if (game.empty() || cache.empty())
        throw std::runtime_error("no game or cache folder");
    const auto maps = game / L"citadel" / L"maps";
    map_grid::BakeOptions options;
    options.grid_n = 1024;
    std::string error;
    // Match replays (including Street Brawl) name their map "start" in the header;
    // start.vpk is a stub with no world physics. Matches are played on dl_midtown, so a
    // named map that is missing or has no collision falls back to it.
    for (const std::string& name : {map, std::string("dl_midtown")}) {
        const auto vpk = maps / (name + ".vpk");
        std::error_code ec;
        if (!std::filesystem::is_regular_file(vpk, ec))
            continue;
        auto grid = std::make_shared<map_grid::MapGrid>();
        std::string attempt;
        if (map_grid::load_or_bake_map_grid(vpk, cache, options, *grid, nullptr, &attempt)) {
            std::lock_guard<std::mutex> lock(gBakedFromMutex);
            gBakedFrom = name;
            return grid;
        }
        error += (error.empty() ? "" : "; ") + name + ": " + attempt;
        if (name == "dl_midtown")
            break;
    }
    throw std::runtime_error(error.empty() ? "no map VPK found" : error);
}

// Weather preparation that is not per device: every weather-stack shader's bytecode
// (embedded at build time, so normally only unpacked; compiled in parallel and disk-cached
// when not) and the wind's 64^3 noise volume (disk-cached, else built in parallel). Done
// once per process on a worker started as soon as the editor sends weather, so the game's
// render thread never waits for it (a stall there ran past the replay warm-up's time
// limit on the first Play), and a reclaim or a new device only creates the shader objects.
std::once_flag gShaderPrep;
std::thread gShaderThread;
std::atomic<bool> gPrepDone{false};

void prepare_weather_now() noexcept {
    env::EnvRendererDX11::precompile();
    env::WindFluidSolverDX11::precompile();
    env::PrecipitationRendererDX11::precompile();
    env::GpuViewBuilderDX11::precompile();
    atmosphere::RendererDX11::precompile();
    lens_rain::Renderer::precompile();
    env::WindFluidSolverDX11::precompute_gust_noise();
    gPrepDone.store(true);
}

void start_shader_prep() noexcept {
    try {
        std::call_once(gShaderPrep, [] {
            gShaderThread = std::thread(prepare_weather_now);
            gShaderThread.detach();
        });
    } catch (...) {
    }
}

bool shaders_ready() noexcept {
    return gPrepDone.load();
}

// The view builder, the atmosphere passes and the profiler: everything the fog layer and
// sky swap need.
bool ensure_base(ID3D11Device* device) {
    if (!gGpu || gGpu->device != device) {
        gGpu = std::make_unique<Gpu>();
        gGpu->device = device;
    }
    if (gGpu->base_ready)
        return true;
    if (gGpu->failed)
        return false;
    std::string error;
    if (!gGpu->view.initialize(device, &error) || !gGpu->atmo.initialize(device, &error)) {
        gGpu->failed = true;
        char text[192];
        std::snprintf(text, sizeof(text), "weather unavailable: %.150s", error.c_str());
        set_status(text);
        return false;
    }
    gGpu->profiler.initialize(device);
    gGpu->base_ready = true;
    return true;
}

bool ensure_gpu(ID3D11Device* device) {
    if (!ensure_base(device))
        return false;
    if (gGpu->weather_ready)
        return true;
    if (gGpu->failed)
        return false;
    std::string error;
    if (!gGpu->solver.initialize(device, &error) || !gGpu->env.initialize(device, &error) ||
        !gGpu->precip.initialize(device, &error)) {
        gGpu->failed = true;
        char text[192];
        std::snprintf(text, sizeof(text), "weather unavailable: %.150s", error.c_str());
        set_status(text);
        return false;
    }
    gGpu->weather_ready = true;
    return true;
}

std::wstring widen(const std::string& utf8) {
    if (utf8.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                      int(utf8.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(std::size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), int(utf8.size()), out.data(),
                        n);
    return out;
}

LoadedSky load_sky(atmosphere::SkyKind kind, std::uint32_t index, std::string path) {
    LoadedSky out;
    try {
        if (kind == atmosphere::SkyKind::Procedural) {
            atmosphere::Image img = atmosphere::procedural_sky(index);
            out.ok = atmosphere::pack_panorama_half(img, out.packed, &out.error);
        } else if (kind == atmosphere::SkyKind::Stock) {
            std::ifstream file(widen(path), std::ios::binary | std::ios::ate);
            if (!file) {
                out.error = "the stock sky cache is not ready yet";
                return out;
            }
            const std::streamoff size = file.tellg();
            if (size <= 0 || size > 64LL * 1024LL * 1024LL) {
                out.error = "the stock sky cache is invalid";
                return out;
            }
            std::vector<std::uint8_t> bytes;
            bytes.resize(static_cast<std::size_t>(size));
            file.seekg(0, std::ios::beg);
            if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) {
                out.error = "the stock sky cache could not be read";
                return out;
            }
            out.cube = true;
            out.ok = atmosphere::parse_cache(bytes.data(), bytes.size(), out.cube_data, &out.error);
        } else if (kind == atmosphere::SkyKind::Custom) {
            atmosphere::Image img;
            if (atmosphere::load_image_file(widen(path), img, out.hdr, &out.error))
                out.ok = atmosphere::pack_panorama_half(img, out.packed, &out.error);
        }
    } catch (const std::exception& e) {
        out.ok = false;
        out.error = e.what();
    } catch (...) {
        out.ok = false;
        out.error = "the sky could not be loaded";
    }
    return out;
}

// Keeps the shot's sky uploaded: loads a new choice on a worker, then uploads it here (on
// the Present thread). An export waits for the load so every recorded frame has its sky.
// Returns whether the requested sky is ready to draw.
bool ensure_sky(Gpu& gpu, ID3D11DeviceContext* ctx, const atmosphere::Settings& atmo,
                bool exporting) {
    (void)ctx;
    if (!atmo.sky_on()) {
        if (!gpu.sky_key.empty())
            gpu.atmo.clear_sky();
        gpu.sky_key.clear();
        return false;
    }
    char head[32];
    std::snprintf(head, sizeof(head), "%u:%u:", unsigned(atmo.sky_kind), atmo.sky_index);
    const std::string key = head + atmo.sky_path;
    if (key == gpu.sky_key && gpu.atmo.has_sky())
        return true;
    if (!gpu.sky_load || gpu.sky_load->key != key) {
        if (gpu.sky_load) {
            if (exporting) {
                gpu.sky_load->result.wait();
                gpu.sky_load.reset();
            } else if (gpu.sky_load->result.wait_for(std::chrono::seconds(0)) !=
                       std::future_status::ready) {
                return false; // let the load in flight finish first (never block on it)
            }
        }
        if (!exporting && key == gpu.sky_failed && GetTickCount64() < gpu.sky_retry)
            return false;
        auto load = std::make_unique<SkyLoad>();
        load->key = key;
        try {
            load->result = std::async(std::launch::async, load_sky, atmo.sky_kind, atmo.sky_index,
                                      atmo.sky_path);
        } catch (...) {
            return false;
        }
        gpu.sky_load = std::move(load);
    }
    if (exporting)
        gpu.sky_load->result.wait();
    else if (gpu.sky_load->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
    LoadedSky loaded = gpu.sky_load->result.get();
    gpu.sky_load.reset();
    std::string error = loaded.error;
    const bool uploaded =
        loaded.ok && (loaded.cube ? gpu.atmo.set_cube(loaded.cube_data, &error)
                                  : gpu.atmo.set_panorama_packed(loaded.packed, loaded.hdr, &error));
    if (!uploaded) {
        gpu.sky_failed = key;
        const bool pending_cache = error == "the stock sky cache is not ready yet";
        gpu.sky_retry = GetTickCount64() + (pending_cache ? 250 : 2000);
        char text[200];
        std::snprintf(text, sizeof(text), "sky: %.180s", error.c_str());
        set_status(text);
        return false;
    }
    gpu.sky_key = key;
    gpu.sky_failed.clear();
    return true;
}

// Starts loading (or baking) `map`'s grid on a worker unless it is loaded, in flight or
// failed. Any thread: the editor poll thread calls it as soon as weather arrives, so the
// grid loads alongside the shader prep instead of after it. Caller holds gBakeMutex.
bool start_bake_locked(const std::string& map) {
    if (map.empty() || map == gFailedMap || gBake || (gGridCache.grid && gGridCache.map == map))
        return false;
    auto bake = std::make_unique<Bake>();
    bake->map = map;
    bake->result = std::async(std::launch::async, bake_grid, map);
    gBake = std::move(bake);
    return true;
}

void start_map_grid_prep(const std::string& map) noexcept {
    try {
        bool started = false;
        {
            std::lock_guard<std::mutex> lock(gBakeMutex);
            started = start_bake_locked(map);
        }
        if (started)
            set_status("weather: preparing the map grid");
    } catch (...) {
    }
}

// The grid for `map` is uploaded once its background bake finishes.
bool ensure_grid(const std::string& map) {
    Gpu& gpu = *gGpu;
    if (gpu.grid_map == map && gpu.solver.has_grid())
        return true;
    std::shared_ptr<map_grid::MapGrid> grid;
    std::string error;
    {
        std::lock_guard<std::mutex> lock(gBakeMutex);
        if (map.empty() || map == gFailedMap)
            return false;
        if (gGridCache.grid && gGridCache.map == map) {
            grid = gGridCache.grid; // loaded before (a reclaim or a new device): upload again
        } else {
            // Never drop an unfinished future: its destructor would block this frame until
            // the old bake ends. A different map waits for the bake in flight to finish first.
            if (gBake && gBake->map != map) {
                if (gBake->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    return false;
                gBake.reset();
            }
            if (!gBake) {
                bool started = false;
                try {
                    started = start_bake_locked(map);
                } catch (...) {
                    return false;
                }
                if (started)
                    set_status("weather: preparing the map grid");
                return false;
            }
            if (gBake->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return false;
            try {
                grid = gBake->result.get();
            } catch (const std::exception& e) {
                error = e.what();
            } catch (...) {
                error = "unknown failure";
            }
            gBake.reset();
            if (grid) {
                gGridCache.map = map;
                gGridCache.grid = grid;
            } else {
                gFailedMap = map;
            }
        }
    }
    if (!grid || !gpu.solver.upload_map_grid(*grid, 256, &error)) {
        {
            std::lock_guard<std::mutex> lock(gBakeMutex);
            gFailedMap = map;
        }
        char text[480];
        std::snprintf(text, sizeof(text), "weather: the map grid could not be prepared: %.440s",
                      error.c_str());
        set_status(text);
        return false;
    }
    gpu.grid_map = map;
    gpu.grid_cpu = grid;
    {
        std::lock_guard<std::mutex> lock(gBakedFromMutex);
        char text[160];
        std::snprintf(text, sizeof(text), "weather: map grid ready from %s.vpk (replay map '%s')",
                      gBakedFrom.c_str(), map.c_str());
        set_status(text);
    }
    return true;
}

DXGI_FORMAT typeless_depth(DXGI_FORMAT format, DXGI_FORMAT& srv_format) {
    switch (format) {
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

// The textures one view's inputs are copied into (the main viewport's, or a frozen
// secondary view's).
struct InputCopies {
    ComPtr<ID3D11Texture2D>& color;
    ComPtr<ID3D11ShaderResourceView>& color_srv;
    D3D11_TEXTURE2D_DESC& color_desc;
    ComPtr<ID3D11Texture2D>& depth;
    ComPtr<ID3D11ShaderResourceView>& depth_srv;
    D3D11_TEXTURE2D_DESC& depth_desc;
};

// Copies the back buffer and the scene depth into textures the passes can sample.
bool copy_inputs(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* back_buffer,
                 ID3D11Texture2D* scene_depth, InputCopies gpu, bool quiet = false) {
    D3D11_TEXTURE2D_DESC cd{};
    back_buffer->GetDesc(&cd);
    if (cd.SampleDesc.Count != 1 || cd.ArraySize != 1)
        return false;
    if (!gpu.color || cd.Width != gpu.color_desc.Width || cd.Height != gpu.color_desc.Height ||
        cd.Format != gpu.color_desc.Format) {
        gpu.color.Reset();
        gpu.color_srv.Reset();
        D3D11_TEXTURE2D_DESC d = cd;
        d.MipLevels = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        d.CPUAccessFlags = 0;
        d.MiscFlags = 0;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &gpu.color)) ||
            FAILED(device->CreateShaderResourceView(gpu.color.Get(), nullptr, &gpu.color_srv))) {
            gpu.color.Reset();
            return false;
        }
        gpu.color_desc = cd;
    }
    D3D11_TEXTURE2D_DESC dd{};
    scene_depth->GetDesc(&dd);
    DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
    const DXGI_FORMAT copy_format = typeless_depth(dd.Format, srv_format);
    if (copy_format == DXGI_FORMAT_UNKNOWN || dd.SampleDesc.Count != 1 || dd.ArraySize != 1)
        return false;
    if (!gpu.depth || dd.Width != gpu.depth_desc.Width || dd.Height != gpu.depth_desc.Height ||
        dd.Format != gpu.depth_desc.Format) {
        char text[160];
        std::snprintf(text, sizeof(text), "weather: scene depth %ux%u (format %d) for a %ux%u frame",
                      dd.Width, dd.Height, int(dd.Format), gpu.color_desc.Width,
                      gpu.color_desc.Height);
        if (!quiet)
            set_status(text);
        gpu.depth.Reset();
        gpu.depth_srv.Reset();
        D3D11_TEXTURE2D_DESC d = dd;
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
        if (FAILED(device->CreateTexture2D(&d, nullptr, &gpu.depth)) ||
            FAILED(device->CreateShaderResourceView(gpu.depth.Get(), &sv, &gpu.depth_srv))) {
            gpu.depth.Reset();
            return false;
        }
        gpu.depth_desc = dd;
    }
    ctx->CopyResource(gpu.color.Get(), back_buffer);
    ctx->CopyResource(gpu.depth.Get(), scene_depth);
    return true;
}

} // namespace

// Adopts the replay reader's cells for the open store `path` when their file is newer than
// the ones adopted (`always`: whenever the file exists, as when the store was just opened).
void adopt_replay_cells(const std::string& path, bool always) {
    try {
        const auto seed = std::filesystem::u8path(path + ".replay");
        std::error_code ec;
        const auto when = std::filesystem::last_write_time(seed, ec);
        if (ec)
            return;
        {
            std::lock_guard<std::mutex> lock(gTrailsMutex);
            if (gTracks.path != path || (!always && gTracks.adopted == when))
                return;
        }
        weather::trails::Store read;
        std::string error;
        if (!read.load(path + ".replay", &error) || read.seen().empty()) {
            char text[200];
            std::snprintf(text, sizeof(text), "weather: replay hero tracks not read (%s)",
                          error.c_str());
            set_status(text);
            std::lock_guard<std::mutex> lock(gTrailsMutex);
            if (gTracks.path == path)
                gTracks.adopted = when; // not again until it changes
            return;
        }
        std::lock_guard<std::mutex> lock(gTrailsMutex);
        if (gTracks.path != path)
            return;
        gTracks.store.adopt(read);
        gTracks.adopted = when;
        ++gTracks.generation;
        gTracks.journal.clear();
        gTracks.dirty = true;
        gTracks.changed = std::chrono::steady_clock::time_point{}; // save soon
        char text[120];
        std::snprintf(text, sizeof(text), "weather: hero tracks from the replay (%zu cells)",
                      read.size());
        set_status(text);
    } catch (...) {
        set_status("weather: replay hero tracks failed");
    }
}

// Opens the replay's track store the editor names (saving the previous one), and saves the
// open store while it has unsaved cells: every few seconds while playing, at once on a pause.
void update_trail_recording() noexcept {
    try {
        const auto block = std::atomic_load(&gTrailsBlock);
        const auto controls = block ? weather::trails::decode(*block) : std::nullopt;
        const std::string want = controls ? controls->store_path : std::string();
        const std::string want_replay = controls ? replay_stem(controls->replay.c_str())
                                                 : std::string();
        static auto last_save = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        std::string save_path;
        std::unique_ptr<weather::trails::Store> to_save;
        bool reopen = false;
        {
            std::lock_guard<std::mutex> lock(gTrailsMutex);
            reopen = want != gTracks.path;
            reopen = reopen || want_replay != gTracks.replay;
            // Once playback has stopped adding (a pause, a stop, a seek), or every 20 s.
            const bool due = now - gTracks.changed > std::chrono::seconds(1) ||
                             now - last_save > std::chrono::seconds(20);
            if (gTracks.dirty && !gTracks.path.empty() && (reopen || due)) {
                to_save = std::make_unique<weather::trails::Store>(gTracks.store);
                save_path = gTracks.path;
                gTracks.dirty = false;
                last_save = now;
            }
        }
        // The replay reader's cells, when its file is new or newer than the one adopted (it is
        // written once, in the background, after Dolly opens the replay).
        if (!reopen && !want.empty()) {
            static auto last_look = std::chrono::steady_clock::time_point{};
            if (now - last_look > std::chrono::seconds(2)) {
                last_look = now;
                adopt_replay_cells(want, false);
            }
        }
        if (to_save) {
            std::string error;
            if (!to_save->save(save_path, &error)) {
                {
                    std::lock_guard<std::mutex> lock(gTrailsMutex);
                    if (gTracks.path == save_path)
                        gTracks.dirty = true; // try again later
                }
                char text[200];
                std::snprintf(text, sizeof(text), "weather: hero tracks not saved (%s)",
                              error.c_str());
                set_status(text);
            }
        }
        if (reopen) {
            auto loaded = std::make_unique<weather::trails::Store>();
            std::string error;
            if (!want.empty() && !loaded->load(want, &error)) {
                char text[200];
                std::snprintf(text, sizeof(text), "weather: hero tracks start afresh (%s)",
                              error.c_str());
                set_status(text);
                loaded->clear();
            }
            std::lock_guard<std::mutex> lock(gTrailsMutex);
            gTracks.path = want;
            gTracks.replay = want_replay;
            gTracks.store = std::move(*loaded);
            ++gTracks.generation;
            gTracks.journal.clear();
            gTracks.dirty = false;
            gTracks.prev_time = -1.0;
            gTracks.prev.clear();
            gTracks.adopted = {};
            gTracksOn.store(!want.empty(), std::memory_order_relaxed);
        }
        if (reopen && !want.empty())
            adopt_replay_cells(want, true);
    } catch (...) {
        set_status("weather: hero tracks failed");
    }
}

void poll_editor_block(const unsigned char* memory) noexcept {
    if (!memory)
        return;
    accept_seqlocked(memory + weather::trails::kWireOffset, gTrailsBlock,
                     [](const weather::trails::Wire& w) {
                         return weather::trails::decode(w).has_value();
                     });
    update_trail_recording();
    accept_seqlocked(memory + atmosphere::kWireOffset, gAtmoBlock,
                     [](const atmosphere::Wire& w) { return atmosphere::decode(w).has_value(); });
    accept_seqlocked(memory + atmosphere::kWireExtOffset, gAtmoExtBlock,
                     [](const atmosphere::WireExt& w) {
                         float tint[3];
                         return atmosphere::decode_ext(w, tint);
                     });
    weather::Wire wire{};
    if (accept_seqlocked(
            memory + weather::kWireOffset, gBlock,
            [](const weather::Wire& w) { return weather::decode(w).has_value(); }, wire)) {
        start_shader_prep(); // compile ahead of the first weather frame
        // Load (or bake) the map grid alongside, rather than after the shaders and the first
        // weather frame: anything that draws with the grid starts it.
        const auto settings = weather::decode(wire);
        const auto atmo_block = std::atomic_load(&gAtmoBlock);
        const auto atmo = atmo_block ? atmosphere::decode(*atmo_block) : std::nullopt;
        const bool wants_grid = (settings && settings->enabled()) || emitter_count() > 0 ||
                                lens_rain_runtime::wet_ground() > 0.0f ||
                                (atmo && atmo->fog_on() && atmo->fog_clear_indoors);
        if (wants_grid)
            start_map_grid_prep(weather::map_name(wire));
        char text[96];
        std::snprintf(text, sizeof(text), "weather: block %u received (preset %u, map '%s')",
                      wire.sequence, wire.preset, weather::map_name(wire).c_str());
        set_status(text);
    }
}

double hero_track_coverage() noexcept {
    try {
        const auto block = std::atomic_load(&gTrailsBlock);
        const auto controls = block ? weather::trails::decode(*block) : std::nullopt;
        if (!controls || controls->store_path.empty())
            return -1.0;
        const double now = gReplayTime.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(gTrailsMutex);
        if (gTracks.path != controls->store_path || !store_matches(gTracks))
            return -1.0; // still opening, or another replay is loaded
        // The ten seconds up to the moment on screen (where fresh tracks show).
        const double start = std::max(0.0, now - 10.0), end = std::max(now, start + 1e-3);
        double covered = 0.0;
        for (const auto& range : gTracks.store.seen())
            covered += std::max(0.0, std::min(range.second, end) - std::max(range.first, start));
        return covered >= (end - start) - 0.5 ? 1.0 : covered / (end - start);
    } catch (...) {
        return -1.0;
    }
}

void publish_clock(double replay_time, double tick_interval, bool playing, bool paused,
                   bool seeking, const float (*heroes)[3], uint32_t hero_count,
                   const uint32_t* slots, const char* replay_name) noexcept {
    // Hero tracks: every hero seen while the replay moves forward (never paused or seeking),
    // into this replay's store, on its fixed grid of cells.
    if (gTracksOn.load(std::memory_order_relaxed)) {
        try {
            std::lock_guard<std::mutex> lock(gTrailsMutex);
            TrackStore& tracks = gTracks;
            if (replay_name) {
                std::string stem = replay_stem(replay_name);
                if (stem != tracks.playing) {
                    tracks.playing = std::move(stem);
                    ++tracks.generation; // drawn or not, by whether it matches
                    tracks.journal.clear();
                }
            }
            const bool moving = playing && !paused && !seeking && std::isfinite(replay_time) &&
                                replay_time >= 0.0 && store_matches(tracks);
            if (!moving) {
                tracks.prev_time = -1.0;
                tracks.prev.clear();
            } else {
                const double step = replay_time - tracks.prev_time;
                std::vector<std::pair<std::uint32_t, std::array<float, 3>>> now;
                for (uint32_t i = 0; heroes && slots && i < hero_count; ++i) {
                    const float* o = heroes[i];
                    if (std::isfinite(o[0]) && std::isfinite(o[1]) && std::isfinite(o[2]))
                        now.push_back({slots[i], {o[0], o[1], o[2]}});
                }
                std::sort(now.begin(), now.end(),
                          [](const auto& a, const auto& b) { return a.first < b.first; });
                // Steps over about five cells (a hitch, a skip) leave their cells to a smoother
                // pass: a long straight line baked in for good is worse. Heavy weather at 4x
                // can still take ~0.3 s a frame. Frames without heroes (the roster not read
                // yet) mark nothing as seen.
                if (tracks.prev_time >= 0.0 && step > 0.0 && step <= 0.35 && !now.empty() &&
                    !tracks.prev.empty()) {
                    std::vector<std::int32_t> written;
                    for (const auto& hero : now) {
                        const auto before = std::lower_bound(
                            tracks.prev.begin(), tracks.prev.end(), hero.first,
                            [](const auto& p, std::uint32_t s) { return p.first < s; });
                        if (before == tracks.prev.end() || before->first != hero.first)
                            continue;
                        written.clear();
                        tracks.store.add_step(tracks.prev_time, replay_time, hero.first,
                                              before->second.data(), hero.second.data(),
                                              &written);
                        for (const std::int32_t grid : written) {
                            // Filled in behind later cells: only a joint that already joined
                            // the cells around it changes what is drawn (a rebuild); otherwise
                            // its two new joints are added (the one after it as its successor's).
                            const auto effect = tracks.store.insert_effect(hero.first, grid);
                            if (effect.rejoin || tracks.journal.size() > (1u << 20)) {
                                ++tracks.generation;
                                tracks.journal.clear();
                                continue;
                            }
                            tracks.journal.emplace_back(hero.first, grid);
                            if (effect.next >= 0)
                                tracks.journal.emplace_back(hero.first, effect.next);
                        }
                        tracks.dirty = tracks.dirty || !written.empty();
                    }
                    tracks.dirty = tracks.store.add_seen(tracks.prev_time, replay_time) ||
                                   tracks.dirty;
                    tracks.changed = std::chrono::steady_clock::now();
                }
                if (step != 0.0) { // a repeated frame keeps the frame before it
                    tracks.prev_time = replay_time;
                    tracks.prev.swap(now);
                }
            }
        } catch (...) {
        }
    }
    if (std::isfinite(replay_time)) {
        Heroes next;
        next.time = replay_time;
        for (uint32_t i = 0; heroes && i < hero_count && next.count < env::kMaxFluidBodies; ++i) {
            const float* o = heroes[i];
            if (std::isfinite(o[0]) && std::isfinite(o[1]) && std::isfinite(o[2]) &&
                std::abs(o[0]) < 1e6f && std::abs(o[1]) < 1e6f && std::abs(o[2]) < 1e6f) {
                std::memcpy(next.origin[next.count++], o, sizeof(float) * 3);
            }
        }
        {
            std::lock_guard<std::mutex> lock(gHeroesMutex);
            gHeroes = next;
        }
        gReplayTime.store(replay_time, std::memory_order_relaxed);
    }
    if (std::isfinite(tick_interval) && tick_interval > 0.0 && tick_interval < 1.0)
        gTickInterval.store(tick_interval, std::memory_order_relaxed);
    gPlaying.store(playing, std::memory_order_relaxed);
    gSeeking.store(seeking, std::memory_order_relaxed);
}

std::uint32_t live_hero_origins(float (*out)[3], std::uint32_t max_count) noexcept {
    if (!out || max_count == 0)
        return 0;
    std::lock_guard<std::mutex> lock(gHeroesMutex);
    const std::uint32_t n = (std::min)(gHeroes.count, max_count);
    for (std::uint32_t i = 0; i < n; ++i)
        std::memcpy(out[i], gHeroes.origin[i], sizeof(float) * 3);
    return n;
}

LensInputs lens_inputs(const float camera[3]) noexcept {
    LensInputs out;
    try {
        const auto block = std::atomic_load(&gBlock);
        const auto settings = block ? weather::decode(*block) : std::nullopt;
        if (!settings || !settings->enabled() || !gGpu || !gGpu->grid_cpu || !camera)
            return out;
        const map_grid::MapGrid& g = *gGpu->grid_cpu;
        const weather::Resolved resolved = weather::resolve(*settings);
        out.raining = resolved.precipitation.kind == weather::Precipitation::Rain;
        out.rain_rate = out.raining ? resolved.precipitation.rate : 0.0f;
        out.wind_xy[0] = resolved.fluid.wind_x;
        out.wind_xy[1] = resolved.fluid.wind_y;
        out.under_cover = map_grid::cover_above(g, camera[0], camera[1], camera[2]);
        out.valid = true;
    } catch (...) {
        out = LensInputs{};
    }
    return out;
}

bool ground_height_at(float x, float y, float ref_z, float& out_z) noexcept {
    try {
        if (!gGpu || !gGpu->grid_cpu)
            return false;
        const map_grid::MapGrid& g = *gGpu->grid_cpu;
        if (!g.valid())
            return false;
        const float fx = (x - g.origin_x) / g.cell_units;
        const float fy = (y - g.origin_y) / g.cell_units;
        if (fx < 0.0f || fy < 0.0f || fx >= float(g.width) || fy >= float(g.height))
            return false;        const std::size_t cx = std::min<std::size_t>(std::size_t(fx), g.width - 1);
        const std::size_t cy = std::min<std::size_t>(std::size_t(fy), g.height - 1);
        const std::size_t index = cy * g.width + cx;
        // Prefer the highest walkable floor at or below the camera (with a small
        // allowance for curbs/stairs), else fall back to street_z.
        float best = map_grid::kNoFloorZ;
        const auto& floors = g.floor_z[index];
        for (int k = 0; k < map_grid::kFloorLayers; ++k) {
            const float f = floors[k];
            if (f <= map_grid::kNoFloorZ * 0.5f)
                continue;
            if (f <= ref_z + 48.0f && f > best)
                best = f;
        }
        if (best <= map_grid::kNoFloorZ * 0.5f)
            best = g.street_z[index];
        if (!std::isfinite(best) || best <= map_grid::kNoFloorZ * 0.5f)
            return false;
        out_z = best;
        return true;
    } catch (...) {
        return false;
    }
}

namespace {
// ---- live depth surface probe (UI request -> Present 1x1 readback) ----
// A request is a plain atomic tuple, so the UI thread never blocks and an idle
// editor costs nothing. The Present side keeps one 1x1 staging texture and one
// staging copy of each per-view calibration buffer; both are released with the
// device. Only a drag in Surface placement mode ever asks for a copy.
constexpr std::size_t kProbeCalibrationSlots = env::GpuViewBuilderDX11::kMaxCandidates;
constexpr std::uint32_t kProbeCalibrationBytes = 640;

std::atomic<bool> gProbeActive{false};
std::atomic<float> gProbeScreenX{0.0f};
std::atomic<float> gProbeScreenY{0.0f};
std::atomic<float> gProbeViewW{0.0f};
std::atomic<float> gProbeViewH{0.0f};
std::atomic<std::uint64_t> gProbeSerial{0};
std::mutex gProbeResultMutex;
SurfaceProbeResult gProbeResult;

// Staged copies of a frame's per-view calibration candidates.
struct CalibrationStage {
    std::array<ComPtr<ID3D11Buffer>, kProbeCalibrationSlots> buffers;
    std::array<std::uint32_t, kProbeCalibrationSlots> bytes{};
    std::uint32_t count = 0;

    void reset() noexcept {
        for (auto& buffer : buffers)
            buffer.Reset();
        bytes.fill(0);
        count = 0;
    }
};

// Copy the calibration candidates too; the projection is only trusted after
// read_per_view_projection validates the buffer contents.
void copy_calibration(ID3D11Device* device, ID3D11DeviceContext* context,
                      const depth::SceneFrame* frame, CalibrationStage& stage) noexcept {
    std::array<depth::ProjectionBuffer, kProbeCalibrationSlots> buffers{};
    const std::size_t count = frame->calibration(buffers.data(), buffers.size());
    stage.count = 0;
    for (std::size_t index = 0; index < count && index < kProbeCalibrationSlots; ++index) {
        const auto& input = buffers[index];
        if (!input.buffer || input.offset % 16 || input.bytes % 16)
            continue;
        D3D11_BUFFER_DESC input_desc{};
        input.buffer->GetDesc(&input_desc);
        if (input.offset > input_desc.ByteWidth || input.bytes > input_desc.ByteWidth - input.offset)
            continue;
        const std::uint32_t bytes =
            std::min(kProbeCalibrationBytes, input.bytes ? input.bytes : input_desc.ByteWidth -
                                                                       input.offset);
        if (bytes < 464)
            continue;
        const std::uint32_t slot = stage.count;
        auto& target = stage.buffers[slot];
        if (!target || stage.bytes[slot] != bytes) {
            target.Reset();
            D3D11_BUFFER_DESC staging{};
            staging.ByteWidth = bytes;
            staging.Usage = D3D11_USAGE_STAGING;
            staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateBuffer(&staging, nullptr, target.GetAddressOf())))
                continue;
        }
        D3D11_BOX range{input.offset, 0, 0, input.offset + bytes, 1, 1};
        context->CopySubresourceRegion(stage.buffers[slot].Get(), 0, 0, 0, 0, input.buffer, 0,
                                       &range);
        stage.bytes[slot] = bytes;
        ++stage.count;
    }
}

// Map the staged candidates and pick the one validated projection. `stalled`
// reports a candidate the GPU has not finished (scanning stops there).
void resolve_calibration(ID3D11DeviceContext* context, const CalibrationStage& stage,
                         std::uint32_t width, std::uint32_t height, UINT map_flags,
                         depth::Projection& chosen, bool& have_projection, bool& ambiguous,
                         bool& stalled) noexcept {
    for (std::uint32_t index = 0; index < stage.count; ++index) {
        D3D11_MAPPED_SUBRESOURCE buffer{};
        const HRESULT buffer_result =
            context->Map(stage.buffers[index].Get(), 0, D3D11_MAP_READ, map_flags, &buffer);
        if (buffer_result == DXGI_ERROR_WAS_STILL_DRAWING) {
            stalled = true;
            break;
        }
        if (FAILED(buffer_result))
            continue;
        depth::Projection candidate{};
        const bool valid = depth::read_per_view_projection(buffer.pData, stage.bytes[index],
                                                           width, height, candidate);
        context->Unmap(stage.buffers[index].Get(), 0);
        if (!valid)
            continue;
        if (!have_projection) {
            chosen = candidate;
            have_projection = true;
        } else {
            // Duplicated per-view bindings are fine; conflicting ones are not.
            ambiguous |= chosen.inverse_z != candidate.inverse_z ||
                         chosen.position != candidate.position ||
                         chosen.forward != candidate.forward || chosen.up != candidate.up ||
                         chosen.view_matrix != candidate.view_matrix;
        }
    }
}

struct ProbeGpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Texture2D> staging;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    CalibrationStage calibration;
    bool pending = false;
    std::uint64_t serial = 0;
    float screen[2]{};
    float view[2]{};
    std::uint32_t width = 0, height = 0;
    int attempts = 0;

    void reset() noexcept {
        staging.Reset();
        calibration.reset();
        device.Reset();
        format = DXGI_FORMAT_UNKNOWN;
        pending = false;
        serial = 0;
        attempts = 0;
        width = height = 0;
    }
};
ProbeGpu gProbe;

void publish_probe(bool valid, const float world[3], std::uint64_t serial) noexcept {
    std::lock_guard<std::mutex> lock(gProbeResultMutex);
    gProbeResult = SurfaceProbeResult{};
    gProbeResult.valid = valid;
    gProbeResult.frame = serial;
    if (valid)
        std::memcpy(gProbeResult.world_pos, world, sizeof(gProbeResult.world_pos));
}

bool probe_depth_format(DXGI_FORMAT format, DXGI_FORMAT& staging) noexcept {
    switch (format) {
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        staging = DXGI_FORMAT_R24G8_TYPELESS;
        return true;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
        staging = DXGI_FORMAT_R32_TYPELESS;
        return true;
    // D32_FLOAT_S8X24: the first four bytes of each texel are the float depth.
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        staging = DXGI_FORMAT_R32G8X24_TYPELESS;
        return true;
    default:
        return false;
    }
}

bool probe_depth_value(const void* data, DXGI_FORMAT format, double& device_z) noexcept {
    if (!data)
        return false;
    if (format == DXGI_FORMAT_R24G8_TYPELESS) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, data, sizeof(bits));
        device_z = double(bits & 0xFFFFFFu) / 16777215.0;
    } else {
        float value = 0;
        std::memcpy(&value, data, sizeof(value));
        if (!std::isfinite(value))
            return false;
        device_z = value;
    }
    return std::isfinite(device_z) && device_z > 1.0e-6 && device_z <= 1.0001;
}

bool probe_world_position(const depth::Projection& projection, double device_z, float ndc_x,
                          float ndc_y, float world[3]) noexcept {
    if (!projection.valid() || !projection.view_valid)
        return false;
    float linear = 0;
    if (!projection.linearize(device_z, linear) || !(linear > 0))
        return false;
    const double tan_x = 1.0 / projection.projection_matrix[0];
    const double tan_y = 1.0 / projection.projection_matrix[5];
    if (!std::isfinite(tan_x) || !std::isfinite(tan_y) || tan_x <= 0 || tan_y <= 0)
        return false;
    const auto& forward = projection.forward;
    const auto& up = projection.up;
    std::array<double, 3> right{forward[1] * up[2] - forward[2] * up[1],
                                forward[2] * up[0] - forward[0] * up[2],
                                forward[0] * up[1] - forward[1] * up[0]};
    const double right_length =
        std::sqrt(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
    if (!(right_length > 1e-6))
        return false;
    for (double& value : right)
        value /= right_length;
    std::array<double, 3> ray{};
    for (int axis = 0; axis < 3; ++axis)
        ray[std::size_t(axis)] =
            forward[axis] + right[std::size_t(axis)] * ndc_x * tan_x + up[axis] * ndc_y * tan_y;
    const double along = ray[0] * forward[0] + ray[1] * forward[1] + ray[2] * forward[2];
    if (!std::isfinite(along) || along <= 0.05)
        return false;
    const double scale = double(linear) / along;
    for (int axis = 0; axis < 3; ++axis) {
        const double value = projection.position[axis] + ray[std::size_t(axis)] * scale;
        if (!std::isfinite(value) || std::abs(value) > 1.0e7)
            return false;
        world[axis] = float(value);
    }
    return true;
}

// Map the pending 1x1 copy and publish its world point. Returns false while the
// GPU has not finished (or the sample is unusable this frame).
bool finish_probe(ID3D11DeviceContext* context) noexcept {
    if (!gProbe.pending || !context)
        return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT result =
        context->Map(gProbe.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT,
                     &mapped);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
        // After a long stall, leave the staging copy untouched for one frame
        // before reusing it; never write into a resource the GPU may still read.
        if (++gProbe.attempts > 8) {
            gProbe.pending = false;
            gProbe.attempts = 9;
        }
        return false;
    }
    if (FAILED(result)) {
        gProbe.pending = false;
        publish_probe(false, nullptr, gProbe.serial);
        return false;
    }
    double device_z = 0;
    const bool depth_ok = probe_depth_value(mapped.pData, gProbe.format, device_z);
    context->Unmap(gProbe.staging.Get(), 0);

    depth::Projection chosen{};
    bool have_projection = false;
    bool ambiguous = false;
    if (depth_ok && gProbe.calibration.count) {
        bool stalled = false;
        resolve_calibration(context, gProbe.calibration, gProbe.width, gProbe.height,
                            D3D11_MAP_FLAG_DO_NOT_WAIT, chosen, have_projection, ambiguous,
                            stalled);
        if (stalled)
            gProbe.attempts = 9; // drop this sample rather than rescan next frame
    }
    gProbe.pending = false;
    float world[3]{};
    const float ndc_x = (gProbe.screen[0] / std::max(1.0f, gProbe.view[0])) * 2.0f - 1.0f;
    const float ndc_y = 1.0f - (gProbe.screen[1] / std::max(1.0f, gProbe.view[1])) * 2.0f;
    const bool valid = depth_ok && have_projection && !ambiguous &&
                       probe_world_position(chosen, device_z, ndc_x, ndc_y, world);
    publish_probe(valid, world, gProbe.serial);
    return valid;
}

void issue_probe(ID3D11Device* device, ID3D11DeviceContext* context,
                 const depth::SceneFrame* frame) noexcept {
    if (!device || !context || !frame || !frame->texture() || !frame->width || !frame->height)
        return;
    D3D11_TEXTURE2D_DESC desc{};
    frame->texture()->GetDesc(&desc);
    if (desc.Width != frame->width || desc.Height != frame->height || desc.SampleDesc.Count != 1 ||
        !(desc.BindFlags & D3D11_BIND_DEPTH_STENCIL))
        return;
    DXGI_FORMAT staging_format = DXGI_FORMAT_UNKNOWN;
    if (!probe_depth_format(desc.Format, staging_format))
        return;
    if (gProbe.device.Get() != device || gProbe.format != staging_format) {
        gProbe.reset();
        gProbe.device = device; // ComPtr holds its own reference
        gProbe.format = staging_format;
    }
    if (!gProbe.staging) {
        D3D11_TEXTURE2D_DESC staging{};
        staging.Width = 1;
        staging.Height = 1;
        staging.MipLevels = 1;
        staging.ArraySize = 1;
        staging.Format = staging_format;
        staging.SampleDesc.Count = 1;
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&staging, nullptr, gProbe.staging.GetAddressOf())))
            return;
    }
    copy_calibration(device, context, frame, gProbe.calibration);
    // Screen (CSS pixels) -> scene pixel. The scene target can be smaller than
    // the recording (internal resolution), so normalize by the requested view.
    const float screen_x = gProbeScreenX.load(std::memory_order_relaxed);
    const float screen_y = gProbeScreenY.load(std::memory_order_relaxed);
    const float view_w = std::max(1.0f, gProbeViewW.load(std::memory_order_relaxed));
    const float view_h = std::max(1.0f, gProbeViewH.load(std::memory_order_relaxed));
    const double fx = double(screen_x) / double(view_w);
    const double fy = double(screen_y) / double(view_h);
    const std::uint32_t px = std::min<std::uint32_t>(
        desc.Width - 1, std::uint32_t(std::clamp(fx, 0.0, 1.0) * double(desc.Width - 1)));
    const std::uint32_t py = std::min<std::uint32_t>(
        desc.Height - 1, std::uint32_t(std::clamp(fy, 0.0, 1.0) * double(desc.Height - 1)));
    D3D11_BOX range{px, py, 0, px + 1, py + 1, 1};
    context->CopySubresourceRegion(gProbe.staging.Get(), 0, 0, 0, 0, frame->texture(), 0, &range);
    gProbe.serial = gProbeSerial.load(std::memory_order_relaxed);
    gProbe.screen[0] = screen_x;
    gProbe.screen[1] = screen_y;
    gProbe.view[0] = view_w;
    gProbe.view[1] = view_h;
    gProbe.width = desc.Width;
    gProbe.height = desc.Height;
    gProbe.attempts = 0;
    gProbe.pending = true;
}
} // namespace

void request_surface_probe(float screen_x, float screen_y, float view_w, float view_h) noexcept {
    if (!std::isfinite(screen_x) || !std::isfinite(screen_y) || !std::isfinite(view_w) ||
        !std::isfinite(view_h) || view_w <= 0 || view_h <= 0) {
        clear_surface_probe();
        return;
    }
    gProbeScreenX.store(screen_x, std::memory_order_relaxed);
    gProbeScreenY.store(screen_y, std::memory_order_relaxed);
    gProbeViewW.store(view_w, std::memory_order_relaxed);
    gProbeViewH.store(view_h, std::memory_order_relaxed);
    gProbeSerial.fetch_add(1, std::memory_order_relaxed);
    gProbeActive.store(true, std::memory_order_release);
}

void clear_surface_probe() noexcept {
    gProbeActive.store(false, std::memory_order_release);
}

bool wants_surface_probe() noexcept {
    return gProbeActive.load(std::memory_order_acquire);
}

std::uint64_t surface_probe_serial() noexcept {
    return gProbeSerial.load(std::memory_order_relaxed);
}

SurfaceProbeResult surface_probe_result() noexcept {
    std::lock_guard<std::mutex> lock(gProbeResultMutex);
    return gProbeResult;
}

void surface_probe_present(ID3D11Device* device, ID3D11DeviceContext* context,
                           const depth::SceneFrame* frame) noexcept {
    try {
        if (!gProbeActive.load(std::memory_order_acquire) && !gProbe.pending)
            return;
        if (!device || !context)
            return;
        // Layered takes and recordings never service a live placement probe.
        const auto recorder = video::status().state;
        if (recorder == video::State::starting || recorder == video::State::recording ||
            recorder == video::State::finalizing ||
            video::current_plate() != video::Plate::Unspecified)
            return;
        if (gProbe.device && gProbe.device.Get() != device) {
            gProbe.reset();
            publish_probe(false, nullptr, 0);
        }
        finish_probe(context);
        // A calibration buffer that is still in flight means its staging copy
        // must not be overwritten this frame; retry on the next Present.
        if (gProbe.attempts >= 9) {
            gProbe.attempts = 0;
            return;
        }
        if (!gProbeActive.load(std::memory_order_acquire) || gProbe.pending)
            return;
        issue_probe(device, context, frame);
    } catch (...) {
        gProbe.pending = false;
    }
}

namespace {
// ---- drag-start surface snapshot (UI request -> Present full-screen readback) ----
// One full-screen depth copy per tile drag, taken before the drag's 3D preview
// exists, decoded into a CPU array of device depth and looked up per frame on
// the CPU. The staging texture lives only between the copy and its decode.
constexpr int kSnapshotMaxMisses = 4;       // Presents with no usable depth before giving up
constexpr int kSnapshotMaxMapWaits = 2;     // non-blocking tries before a blocking map
constexpr int kSnapshotRecaptureSettle = 2; // Presents skipped when the pose changed mid-drag
constexpr double kSnapshotPoseTolerance = 0.1;

enum class SnapshotState { Idle, Pending, Ready, Unavailable };

struct SurfaceSnapshot {
    SnapshotState state = SnapshotState::Idle;
    std::array<double, 7> pose{};
    int settle = 0;
    int misses = 0;
    // Ready: device depth per texel (NaN for sky / empty), top-down.
    std::uint32_t width = 0, height = 0;
    std::vector<float> device_z;
    depth::Projection projection{};
    // The copy in flight (Present thread).
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Texture2D> staging;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    CalibrationStage calibration;
    std::uint32_t copy_width = 0, copy_height = 0;
    bool copied = false;
    int map_waits = 0;

    void release_gpu() noexcept {
        staging.Reset();
        calibration.reset();
        device.Reset();
        format = DXGI_FORMAT_UNKNOWN;
        copy_width = copy_height = 0;
        copied = false;
        map_waits = 0;
    }
    void release_cpu() noexcept {
        std::vector<float>().swap(device_z);
        width = height = 0;
        projection = depth::Projection{};
    }
};
std::mutex gSnapshotMutex;
SurfaceSnapshot gSnapshot;
std::atomic<bool> gSnapshotPending{false};
std::atomic<bool> gSnapshotActive{false};

bool same_pose(const std::array<double, 7>& a, const double* b) noexcept {
    for (std::size_t index = 0; index < a.size(); ++index) {
        double delta = a[index] - b[index];
        if (index >= 3 && index <= 5)
            delta = std::remainder(delta, 360.0);
        if (!(std::abs(delta) <= kSnapshotPoseTolerance))
            return false;
    }
    return true;
}

// Caller holds gSnapshotMutex.
void snapshot_give_up(SurfaceSnapshot& snap) noexcept {
    snap.release_gpu();
    snap.release_cpu();
    snap.state = SnapshotState::Unavailable;
    gSnapshotPending.store(false, std::memory_order_release);
}

// Copy this Present's verified scene depth into a full-size staging texture.
// False when the frame has no usable depth (a miss).
bool issue_snapshot(ID3D11Device* device, ID3D11DeviceContext* context,
                    const depth::SceneFrame* frame, SurfaceSnapshot& snap) noexcept {
    if (!device || !context || !frame || frame->result != depth::SceneResult::ready ||
        !frame->texture() || !frame->width || !frame->height)
        return false;
    // Layered takes and recordings never pay for a placement snapshot.
    const auto recorder = video::status().state;
    if (recorder == video::State::starting || recorder == video::State::recording ||
        recorder == video::State::finalizing ||
        video::current_plate() != video::Plate::Unspecified)
        return false;
    D3D11_TEXTURE2D_DESC desc{};
    frame->texture()->GetDesc(&desc);
    if (desc.Width != frame->width || desc.Height != frame->height ||
        desc.SampleDesc.Count != 1 || desc.MipLevels < 1 || desc.ArraySize < 1 ||
        !(desc.BindFlags & D3D11_BIND_DEPTH_STENCIL))
        return false;
    DXGI_FORMAT staging_format = DXGI_FORMAT_UNKNOWN;
    if (!probe_depth_format(desc.Format, staging_format))
        return false;
    snap.release_gpu();
    D3D11_TEXTURE2D_DESC staging{};
    staging.Width = desc.Width;
    staging.Height = desc.Height;
    staging.MipLevels = 1;
    staging.ArraySize = 1;
    staging.Format = staging_format;
    staging.SampleDesc.Count = 1;
    staging.Usage = D3D11_USAGE_STAGING;
    staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&staging, nullptr, snap.staging.GetAddressOf())))
        return false;
    // Depth-stencil sources copy whole subresources (mip 0, slice 0).
    context->CopySubresourceRegion(snap.staging.Get(), 0, 0, 0, 0, frame->texture(), 0,
                                   nullptr);
    copy_calibration(device, context, frame, snap.calibration);
    snap.device = device;
    snap.format = staging_format;
    snap.copy_width = desc.Width;
    snap.copy_height = desc.Height;
    snap.map_waits = 0;
    snap.copied = true;
    return true;
}

// Map the copy, decode every row into the CPU array and drop the staging
// texture. Returns false only while the GPU has not finished the copy.
bool finish_snapshot(ID3D11DeviceContext* context, SurfaceSnapshot& snap) noexcept {
    const bool wait = snap.map_waits >= kSnapshotMaxMapWaits;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT result = context->Map(snap.staging.Get(), 0, D3D11_MAP_READ,
                                        wait ? 0u : UINT(D3D11_MAP_FLAG_DO_NOT_WAIT), &mapped);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
        ++snap.map_waits;
        return false;
    }
    if (FAILED(result)) {
        snapshot_give_up(snap);
        return true;
    }
    std::vector<float> decoded;
    const bool decoded_ok = snapshot_detail::decode_depth_texels(
        mapped.pData, mapped.RowPitch, snap.copy_width, snap.copy_height, unsigned(snap.format),
        decoded);
    context->Unmap(snap.staging.Get(), 0);
    depth::Projection chosen{};
    bool have_projection = false, ambiguous = false, stalled = false;
    if (decoded_ok)
        resolve_calibration(context, snap.calibration, snap.copy_width, snap.copy_height, 0,
                            chosen, have_projection, ambiguous, stalled);
    const std::uint32_t width = snap.copy_width, height = snap.copy_height;
    // The staging texture and calibration copies are never kept across drags.
    snap.release_gpu();
    if (!decoded_ok || !have_projection || ambiguous || stalled || !chosen.valid() ||
        !chosen.view_valid) {
        snapshot_give_up(snap);
        return true;
    }
    snap.device_z = std::move(decoded);
    snap.width = width;
    snap.height = height;
    snap.projection = chosen;
    snap.state = SnapshotState::Ready;
    gSnapshotPending.store(false, std::memory_order_release);
    return true;
}
} // namespace

namespace snapshot_detail {
bool decode_depth_texels(const void* data, std::size_t row_pitch, std::uint32_t width,
                         std::uint32_t height, unsigned dxgi_format,
                         std::vector<float>& out) noexcept {
    try {
        out.clear();
        if (!data || !width || !height)
            return false;
        const auto format = DXGI_FORMAT(dxgi_format);
        std::size_t stride = 0;
        switch (format) {
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_R32_TYPELESS:
            stride = 4;
            break;
        case DXGI_FORMAT_R32G8X24_TYPELESS:
            stride = 8; // float depth, then 8 stencil bits and 24 unused
            break;
        default:
            return false;
        }
        if (row_pitch < std::size_t(width) * stride)
            return false;
        out.assign(std::size_t(width) * height, std::numeric_limits<float>::quiet_NaN());
        const auto* base = static_cast<const unsigned char*>(data);
        for (std::uint32_t y = 0; y < height; ++y) {
            const unsigned char* row = base + std::size_t(y) * row_pitch;
            float* target = out.data() + std::size_t(y) * width;
            for (std::uint32_t x = 0; x < width; ++x) {
                double device_z = 0;
                if (probe_depth_value(row + std::size_t(x) * stride, format, device_z))
                    target[x] = float(device_z);
            }
        }
        return true;
    } catch (...) {
        out.clear();
        return false;
    }
}

void install_surface_snapshot(const double camera_pose[7], std::uint32_t width,
                              std::uint32_t height, std::vector<float> device_z,
                              const depth::Projection& projection) noexcept {
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    gSnapshot.release_gpu();
    gSnapshot.release_cpu();
    if (!camera_pose || !width || !height ||
        device_z.size() != std::size_t(width) * std::size_t(height)) {
        gSnapshot.state = SnapshotState::Unavailable;
        gSnapshotPending.store(false, std::memory_order_release);
        return;
    }
    for (std::size_t index = 0; index < gSnapshot.pose.size(); ++index)
        gSnapshot.pose[index] = camera_pose[index];
    gSnapshot.device_z = std::move(device_z);
    gSnapshot.width = width;
    gSnapshot.height = height;
    gSnapshot.projection = projection;
    gSnapshot.state = SnapshotState::Ready;
    gSnapshotActive.store(true, std::memory_order_release);
    gSnapshotPending.store(false, std::memory_order_release);
}

bool surface_snapshot_resident() noexcept {
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    return !gSnapshot.device_z.empty() || gSnapshot.staging != nullptr;
}
} // namespace snapshot_detail

void begin_surface_snapshot(const double camera_pose[7]) noexcept {
    if (!camera_pose)
        return;
    for (int index = 0; index < 7; ++index)
        if (!std::isfinite(camera_pose[index]))
            return;
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    if (gSnapshot.state != SnapshotState::Idle && same_pose(gSnapshot.pose, camera_pose))
        return; // Pending, Ready or given up for this very view: keep it
    // A different view mid-drag: the preview may still be on screen for a
    // frame or two after the UI hides it, so let those Presents pass first.
    const bool recapture = gSnapshot.state != SnapshotState::Idle;
    gSnapshot.release_gpu();
    gSnapshot.release_cpu();
    for (std::size_t index = 0; index < gSnapshot.pose.size(); ++index)
        gSnapshot.pose[index] = camera_pose[index];
    gSnapshot.settle = recapture ? kSnapshotRecaptureSettle : 0;
    gSnapshot.misses = 0;
    gSnapshot.state = SnapshotState::Pending;
    gSnapshotActive.store(true, std::memory_order_release);
    gSnapshotPending.store(true, std::memory_order_release);
}

bool surface_snapshot_pending() noexcept {
    return gSnapshotPending.load(std::memory_order_acquire);
}

bool sample_surface_snapshot(float screen_x, float screen_y, float view_w, float view_h,
                             float out_world[3]) noexcept {
    if (!out_world || !std::isfinite(screen_x) || !std::isfinite(screen_y) ||
        !std::isfinite(view_w) || !std::isfinite(view_h) || view_w <= 0 || view_h <= 0)
        return false;
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    const auto& snap = gSnapshot;
    if (snap.state != SnapshotState::Ready || !snap.width || !snap.height ||
        snap.device_z.size() != std::size_t(snap.width) * snap.height)
        return false;
    // Screen (CSS pixels) -> scene texel, exactly as the 1x1 probe maps it.
    const double fx = std::clamp(double(screen_x) / double(view_w), 0.0, 1.0);
    const double fy = std::clamp(double(screen_y) / double(view_h), 0.0, 1.0);
    const std::uint32_t px =
        std::min<std::uint32_t>(snap.width - 1, std::uint32_t(fx * double(snap.width - 1)));
    const std::uint32_t py =
        std::min<std::uint32_t>(snap.height - 1, std::uint32_t(fy * double(snap.height - 1)));
    const float device_z = snap.device_z[std::size_t(py) * snap.width + px];
    if (!std::isfinite(device_z))
        return false; // sky or empty
    const float ndc_x = float(fx) * 2.0f - 1.0f;
    const float ndc_y = 1.0f - float(fy) * 2.0f;
    float world[3]{};
    if (!probe_world_position(snap.projection, double(device_z), ndc_x, ndc_y, world))
        return false;
    std::memcpy(out_world, world, sizeof(world));
    return true;
}

bool surface_snapshot_matches(const double camera_pose[7]) noexcept {
    if (!camera_pose)
        return false;
    for (int index = 0; index < 7; ++index)
        if (!std::isfinite(camera_pose[index]))
            return false;
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    return gSnapshot.state == SnapshotState::Ready && same_pose(gSnapshot.pose, camera_pose);
}

void clear_surface_snapshot() noexcept {
    if (!gSnapshotActive.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    gSnapshot.release_gpu();
    gSnapshot.release_cpu();
    gSnapshot.state = SnapshotState::Idle;
    gSnapshot.settle = gSnapshot.misses = 0;
    gSnapshotPending.store(false, std::memory_order_release);
    gSnapshotActive.store(false, std::memory_order_release);
}

void surface_snapshot_present(ID3D11Device* device, ID3D11DeviceContext* context,
                              const depth::SceneFrame* frame) noexcept {
    if (!gSnapshotPending.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::mutex> lock(gSnapshotMutex);
    auto& snap = gSnapshot;
    try {
        if (snap.state != SnapshotState::Pending)
            return;
        if (snap.copied) {
            if (!device || !context || snap.device.Get() != device) {
                snapshot_give_up(snap);
                return;
            }
            finish_snapshot(context, snap);
            return;
        }
        if (snap.settle > 0) {
            --snap.settle;
            return;
        }
        if (!issue_snapshot(device, context, frame, snap) && ++snap.misses >= kSnapshotMaxMisses)
            snapshot_give_up(snap);
    } catch (...) {
        snapshot_give_up(snap);
    }
}

bool panel_settings(weather::Settings& out) noexcept {
    const auto block = std::atomic_load(&gBlock);
    if (!block)
        return false;
    const auto settings = weather::decode(*block);
    if (!settings)
        return false;
    out = *settings;
    return true;
}

bool panel_atmosphere(atmosphere::Settings& out) noexcept {
    try {
        const auto block = std::atomic_load(&gAtmoBlock);
        const auto settings = block ? atmosphere::decode(*block) : std::nullopt;
        if (!settings)
            return false;
        out = *settings;
        apply_atmo_ext(out);
        return true;
    } catch (...) {
        return false;
    }
}

bool wants_heroes() noexcept {
    if (gTracksOn.load(std::memory_order_relaxed))
        return true; // hero tracks are kept whenever a replay is open
    if (lens_rain_runtime::wet_ground() > 0.0f)
        return true; // wet ground keeps heroes dry via HeroMask
    const auto block = std::atomic_load(&gBlock);
    if (!block)
        return false;
    const auto settings = weather::decode(*block);
    // Wakes push the wind around heroes; the coating keeps heroes clean.
    return settings && settings->enabled() && (settings->hero_wakes || settings->coating > 0.0f);
}

void set_emitters(const env::DirectionalEmitter* emitters, uint32_t count) noexcept {
    try {
        std::lock_guard<std::mutex> lock(gEmittersMutex);
        const uint32_t n = emitters ? std::min<uint32_t>(count, env::kMaxFluidEmitters) : 0u;
        if (n)
            std::copy_n(emitters, n, gEmitters.begin());
        gEmitterCount.store(n, std::memory_order_relaxed);
    } catch (...) {
        gEmitterCount.store(0, std::memory_order_relaxed);
    }
}

void clear_emitters() noexcept {
    set_emitters(nullptr, 0);
}

uint32_t emitter_count() noexcept {
    return gEmitterCount.load(std::memory_order_relaxed);
}

void set_fog_volumes(const fog::FogVolume* volumes, uint32_t count) noexcept {
    try {
        std::lock_guard<std::mutex> lock(gFogVolumesMutex);
        const uint32_t n = volumes ? std::min<uint32_t>(count, fog::kMaxFogVolumes) : 0u;
        if (n)
            std::copy_n(volumes, n, gFogVolumes.begin());
        gFogVolumeCount.store(n, std::memory_order_relaxed);
    } catch (...) {
        gFogVolumeCount.store(0, std::memory_order_relaxed);
    }
}

void clear_fog_volumes() noexcept {
    set_fog_volumes(nullptr, 0);
}

uint32_t fog_volume_count() noexcept {
    return gFogVolumeCount.load(std::memory_order_relaxed);
}

void set_fog_scatter_lights(const fog::StageLightScatter* lights, uint32_t count) noexcept {
    try {
        std::lock_guard<std::mutex> lock(gFogVolumesMutex);
        const uint32_t n = lights ? std::min<uint32_t>(count, fog::kMaxFogScatterLights) : 0u;
        if (n)
            std::copy_n(lights, n, gFogScatterLights.begin());
        gFogScatterLightCount.store(n, std::memory_order_relaxed);
    } catch (...) {
        gFogScatterLightCount.store(0, std::memory_order_relaxed);
    }
}

void clear_fog_scatter_lights() noexcept {
    set_fog_scatter_lights(nullptr, 0);
}

namespace {
uint32_t take_fog_volumes(std::array<fog::FogVolume, fog::kMaxFogVolumes>& out) {
    std::lock_guard<std::mutex> lock(gFogVolumesMutex);
    const uint32_t count =
        std::min<uint32_t>(gFogVolumeCount.load(std::memory_order_relaxed), fog::kMaxFogVolumes);
    std::copy_n(gFogVolumes.begin(), count, out.begin());
    return count;
}

uint32_t take_fog_scatter_lights(
    std::array<fog::StageLightScatter, fog::kMaxFogScatterLights>& out) {
    std::lock_guard<std::mutex> lock(gFogVolumesMutex);
    const uint32_t count = std::min<uint32_t>(
        gFogScatterLightCount.load(std::memory_order_relaxed), fog::kMaxFogScatterLights);
    std::copy_n(gFogScatterLights.begin(), count, out.begin());
    return count;
}
} // namespace

namespace {
// Present thread: copies the published plumes and widens each emitter's floor-relative
// height band across the map's floor span so a plume's 3D sphere is never sliced off at
// a balcony, rooftop or bridge ledge.
uint32_t take_emitters(std::array<env::DirectionalEmitter, env::kMaxFluidEmitters>& out,
                       const env::FluidGridInfo* mg) {
    uint32_t count = 0;
    {
        std::lock_guard<std::mutex> lock(gEmittersMutex);
        count = std::min<uint32_t>(gEmitterCount.load(std::memory_order_relaxed),
                                   env::kMaxFluidEmitters);
        std::copy_n(gEmitters.begin(), count, out.begin());
    }
    for (uint32_t i = 0; i < count; ++i) {
        const float r = std::max(out[i].radius, 24.0f);
        if (mg && mg->width > 0 && mg->height > 0) {
            out[i].height_min = (out[i].world_pos[2] - r * 3.2f) - mg->floor_max - 32.0f;
            out[i].height_max = (out[i].world_pos[2] + r * 3.2f) - mg->floor_min + 32.0f;
        } else {
            out[i].height_min = -4096.0f;
            out[i].height_max = 4096.0f;
        }
    }
    return count;
}
} // namespace

bool wants_scene_depth() noexcept {
    // A live Surface placement probe needs the scene target even when the shot
    // has no weather; the probe itself costs one 1x1 copy while dragging.
    if (wants_surface_probe())
        return true;
    // Stage plumes and localized fog volumes draw over the scene depth, weather on or off.
    if (emitter_count() > 0 || fog_volume_count() > 0)
        return true;
    // A drag-start surface snapshot needs exactly one depth frame; once it is
    // Ready (or given up) the scene target is no longer requested for it.
    if (surface_snapshot_pending())
        return true;
    if (lens_rain_runtime::wet_ground() > 0.0f)
        return true;
    try {
        const auto atmo = std::atomic_load(&gAtmoBlock);
        const auto look = atmo ? atmosphere::decode(*atmo) : std::nullopt;
        if (look && look->active())
            return true;
    } catch (...) {
    }
    const auto block = std::atomic_load(&gBlock);
    if (!block)
        return false;
    const auto settings = weather::decode(*block);
    return settings && settings->enabled();
}

namespace {
// Keeps the GPU's trail segments those of the store's cells inside the shot's window: new
// cells at a hero's newest end are added as they arrive; anything else rebuilds them all.
// Only the tracks that can show at `time` are uploaded: those walked in the last `reach`
// seconds (a track is filled in after that), with half a minute to spare either side so a
// playing replay rebuilds them about twice a minute. Anything outside the editor's window
// never shows.
void ensure_trails(Gpu& gpu, ID3D11DeviceContext* ctx, double time, double reach) {
    const auto block = std::atomic_load(&gTrailsBlock);
    const auto controls = block ? weather::trails::decode(*block) : std::nullopt;
    const double window_start = controls ? controls->window_start : 0.0;
    const double window_end = controls ? controls->window_end : 0.0;
    const double need_start = std::max(window_start, time - reach);
    const double need_end = std::min(window_end, time);
    constexpr double kSpare = 30.0;
    std::vector<env::TrailSegment> segments;
    bool rebuild = false;
    double start = gpu.trails_start, end = gpu.trails_end;
    {
        std::lock_guard<std::mutex> lock(gTrailsMutex);
        const bool same = gpu.trails_generation == gTracks.generation &&
                          gpu.trails_path == gTracks.path && need_start >= gpu.trails_start &&
                          need_end <= gpu.trails_end;
        if (!same) {
            start = std::max(window_start, time - reach - kSpare);
            end = std::min(window_end, time + kSpare);
            rebuild = true;
            gpu.trails_generation = gTracks.generation;
            gpu.trails_path = gTracks.path;
            gpu.trails_start = start;
            gpu.trails_end = end;
            if (store_matches(gTracks) && end > start)
                segments = gTracks.store.segments(start, end);
        } else {
            const auto& journal = gTracks.journal;
            for (std::size_t i = gpu.trails_journal; i < journal.size(); ++i) {
                env::TrailSegment seg{};
                if (gTracks.store.segment_to(journal[i].first, journal[i].second, start, end,
                                             seg))
                    segments.push_back(seg);
            }
        }
        gpu.trails_journal = gTracks.journal.size();
    }
    if (!rebuild && segments.empty())
        return;
    if (!rebuild && gpu.env.append_hero_trails(ctx, segments.data(),
                                               static_cast<uint32_t>(segments.size())))
        return;
    if (!rebuild) {
        // Out of room: start over with all of them.
        std::lock_guard<std::mutex> lock(gTrailsMutex);
        segments = store_matches(gTracks) ? gTracks.store.segments(start, end)
                                          : std::vector<env::TrailSegment>{};
        gpu.trails_journal = gTracks.journal.size();
    }
    const bool ok = gpu.env.set_hero_trails(segments.data(),
                                            static_cast<uint32_t>(segments.size()));
    // Logged when it fails or the store changes, not on every rebuild.
    static std::string logged;
    char text[160];
    std::snprintf(text, sizeof(text), "weather: hero tracks %s (%zu segments)",
                  ok ? "loaded" : "failed", segments.size());
    const std::string key = gpu.trails_path;
    if (!ok || key != logged) {
        logged = key;
        set_status(text);
    }
}
} // namespace

void render(ID3D11Device* device, ID3D11DeviceContext* ctx, IDXGISwapChain* chain,
            ID3D11RenderTargetView* target, const depth::SceneFrame* frame,
            const RenderOptions& options) noexcept {
    // A frozen secondary view (a preview picture-in-picture) reads the weather the main
    // viewport prepared and changes none of it: no probes, idle reclaim, profiler, status,
    // fluid steps, track or drift uploads, and its own input copies.
    const bool pip = options.freeze_simulation;
    const auto note = [pip](const char* text) {
        if (!pip)
            set_status(text);
    };
    try {
        // The depth surface probe is independent of the weather pass: it runs
        // before the weather gate so Surface placement works with weather off.
        if (!pip) {
            surface_probe_present(device, ctx, frame);
            surface_snapshot_present(device, ctx, frame);
        }
        const auto block = std::atomic_load(&gBlock);
        const auto settings = block ? weather::decode(*block) : std::nullopt;
        const auto atmo_block = std::atomic_load(&gAtmoBlock);
        auto atmo = atmo_block ? atmosphere::decode(*atmo_block) : std::nullopt;
        if (atmo)
            apply_atmo_ext(*atmo);
        const float wet_amount = lens_rain_runtime::wet_ground();
        const bool wet_on = wet_amount > 0.0f;
        const bool weather_on = settings && settings->enabled();
        const bool atmo_on = atmo && atmo->active();
        const bool plumes_on = emitter_count() > 0 || fog_volume_count() > 0;
        if (!pip && gGpu && !gGpu->sky_key.empty() && (!atmo || !atmo->sky_on())) {
            gGpu->atmo.clear_sky();
            gGpu->sky_key.clear();
        }
        if (!weather_on && !atmo_on && !wet_on && !plumes_on) {
            if (pip)
                return;
            const auto rec = video::status().state;
            const bool rec_active =
                rec == video::State::starting || rec == video::State::recording;
            if (!rec_active && gGpu &&
                (gGpu->base_ready || gGpu->weather_ready || gGpu->color || gGpu->depth)) {
                if (++gIdleFrames >= kIdleReclaimFrames) {
                    reclaim_gpu_surfaces();
                    gIdleFrames = 0;
                }
            }
            note("weather off");
            return;
        }
        if (!pip)
            gIdleFrames = 0;
        if (!device || !ctx || !target || (!chain && !options.source_color && !pip))
            return;
        // Layered takes: weather belongs in Color and World, in the Effects passes only when
        // the shot includes it, and never in Players (or the depth master, which it never
        // writes). The fog layer and sky swap belong in Color and World only.
        const auto plate = video::current_plate();
        if (plate == video::Plate::Players || plate == video::Plate::Depth)
            return;
        const bool effects_plate =
            plate == video::Plate::EffectsBlack || plate == video::Plate::EffectsWhite;
        bool draw_weather = weather_on && !(effects_plate && !settings->include_in_effects);
        bool draw_wet = !draw_weather && wet_on &&
                        !(effects_plate && !(settings && settings->include_in_effects));
        const bool draw_atmo = atmo_on && !effects_plate;
        // Plumes are scene objects: Color and World, never the Effects passes.
        bool draw_plumes = plumes_on && !effects_plate;
        if (!draw_weather && !draw_wet && !draw_atmo && !draw_plumes)
            return;
        const auto recorder_state = video::status().state;
        const bool recording = recorder_state == video::State::starting ||
                               recorder_state == video::State::recording;
        const double time = gReplayTime.load(std::memory_order_relaxed);
        if (draw_weather && time < 0.0) {
            note("weather: waiting for the replay clock");
            draw_weather = false;
        }
        // With no map named yet, plumes keep the grid already uploaded.
        std::string grid_name = block ? weather::map_name(*block) : std::string();
        if (grid_name.empty() && gGpu)
            grid_name = gGpu->grid_map;
        if (pip) {
            // Draw only what the main viewport has fully prepared.
            if (!gGpu || !gGpu->base_ready)
                return;
            const bool prepared = shaders_ready() && gGpu->weather_ready &&
                                  gGpu->solver.has_grid() && gGpu->solver.fluid_srv();
            if (!prepared) {
                draw_weather = false;
                draw_wet = false;
                draw_plumes = false;
            }
        } else if ((draw_weather || draw_wet || draw_plumes) && !shaders_ready()) {
            // The grid loads alongside the shader prep, never after it.
            start_map_grid_prep(grid_name);
            // An export never skips a frame's weather: it waits for the shaders instead.
            if (recording) {
                prepare_weather_now();
            } else {
                start_shader_prep();
                note("weather: preparing shaders");
                draw_weather = false;
                draw_wet = false;
                draw_plumes = false;
            }
        }
        if (pip) {
            // Nothing to prepare: checked above.
        } else if (draw_weather || draw_wet || draw_plumes) {
            const std::string& map = grid_name;
            if (!ensure_gpu(device) || !ensure_grid(map)) {
                draw_weather = false;
                draw_wet = false;
                draw_plumes = false;
            }
        } else if (draw_atmo && atmo && atmo->fog_on() && atmo->fog_clear_indoors) {
            // Best-effort grid load so Clear indoors can mask roofed spaces even with Weather Off.
            std::string map = block ? weather::map_name(*block) : std::string();
            if (map.empty() && gGpu)
                map = gGpu->grid_map;
            if (!map.empty() && shaders_ready() && ensure_gpu(device))
                ensure_grid(map);
        }
        if (!draw_weather && !draw_wet && !draw_atmo && !draw_plumes)
            return;
        if (pip ? !(gGpu && gGpu->device == device && gGpu->base_ready) : !ensure_base(device))
            return;
        if (!frame || frame->result != depth::SceneResult::ready || !frame->texture()) {
            char text[96];
            std::snprintf(text, sizeof(text), "weather: waiting for scene depth (%s)",
                          !frame             ? "no depth sample"
                          : frame->texture() ? "result not ready"
                                             : "no texture");
            note(text);
            return;
        }

        // The colour `target` shows: an explicit source, a frozen view's own target texture,
        // or the swap chain's back buffer.
        ComPtr<ID3D11Texture2D> back_buffer;
        if (options.source_color) {
            back_buffer = options.source_color;
        } else if (pip) {
            ComPtr<ID3D11Resource> resource;
            target->GetResource(&resource);
            if (!resource || FAILED(resource.As(&back_buffer)))
                back_buffer.Reset();
        }
        if (!back_buffer &&
            (!chain || FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                               reinterpret_cast<void**>(back_buffer.GetAddressOf())))))
            return;
        GpuProfiler* profiler = pip ? nullptr : &gGpu->profiler;
        {
            D3D11_TEXTURE2D_DESC bd{};
            back_buffer->GetDesc(&bd);
            if (profiler)
                profiler->begin(ctx, bd.Width, bd.Height);
        }
        const InputCopies copies =
            pip ? InputCopies{gGpu->pip_color, gGpu->pip_color_srv, gGpu->pip_color_desc,
                              gGpu->pip_depth, gGpu->pip_depth_srv, gGpu->pip_depth_desc}
                : InputCopies{gGpu->color, gGpu->color_srv, gGpu->color_desc, gGpu->depth,
                              gGpu->depth_srv, gGpu->depth_desc};
        if (!copy_inputs(device, ctx, back_buffer.Get(), frame->texture(), copies, pip)) {
            if (profiler)
                profiler->end(ctx);
            note("weather: unsupported back buffer or depth format");
            return;
        }
        if (profiler)
            profiler->mark(ctx);

        std::array<depth::ProjectionBuffer, env::GpuViewBuilderDX11::kMaxCandidates> buffers{};
        const std::size_t count = frame->calibration(buffers.data(), buffers.size());
        std::array<ID3D11Buffer*, env::GpuViewBuilderDX11::kMaxCandidates> candidates{};
        std::array<uint32_t, env::GpuViewBuilderDX11::kMaxCandidates> sizes{};
        uint32_t used = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (!buffers[i].buffer)
                continue;
            uint32_t bytes = buffers[i].bytes;
            if (!bytes) {
                D3D11_BUFFER_DESC bd{};
                buffers[i].buffer->GetDesc(&bd);
                bytes = bd.ByteWidth > buffers[i].offset ? bd.ByteWidth - buffers[i].offset : 0;
            }
            if (buffers[i].offset != 0)
                continue; // the per-view layout starts at the buffer origin
            candidates[used] = buffers[i].buffer;
            sizes[used] = bytes;
            ++used;
        }

        Gpu& gpu = *gGpu;
        // This view's input copies.
        ID3D11Texture2D* const color_tex = copies.color.Get();
        ID3D11ShaderResourceView* const color_srv = copies.color_srv.Get();
        ID3D11ShaderResourceView* const depth_srv = copies.depth_srv.Get();
        std::array<env::DirectionalEmitter, env::kMaxFluidEmitters> plumes{};
        const env::FluidGridInfo plume_mg = gpu.solver.map_grid_info();
        const uint32_t plume_count =
            draw_plumes ? take_emitters(plumes, gpu.solver.has_grid() ? &plume_mg : nullptr) : 0u;
        std::array<fog::FogVolume, fog::kMaxFogVolumes> fog_volumes{};
        std::array<fog::StageLightScatter, fog::kMaxFogScatterLights> fog_lights{};
        const uint32_t fog_vol_count = draw_plumes ? take_fog_volumes(fog_volumes) : 0u;
        const uint32_t fog_light_count =
            (draw_plumes && fog_vol_count > 0) ? take_fog_scatter_lights(fog_lights) : 0u;
        gpu.env.set_fog_volumes(fog_vol_count ? fog_volumes.data() : nullptr, fog_vol_count);
        gpu.env.set_fog_scatter_lights(fog_light_count ? fog_lights.data() : nullptr,
                                       fog_light_count);
        env::EnvCamera camera{};
        camera.width = copies.color_desc.Width;
        camera.height = copies.color_desc.Height;
        camera.reversed_z = true;
        camera.gpu_view =
            gpu.view.build(ctx, candidates.data(), sizes.data(), used, frame->width, frame->height);
        if (profiler)
            profiler->mark(ctx);
        if (!camera.gpu_view) {
            if (profiler)
                profiler->end(ctx);
            return;
        }

        // The sky swap goes first: the weather's haze, flakes and the fog layer then draw over
        // the new sky, and puddles reflect it.
        bool sky_drawn = false;
        // A frozen view draws the sky the main viewport has uploaded, never loads one.
        const bool sky_ready =
            draw_atmo && (pip ? (atmo->sky_on() && !gpu.sky_key.empty() && gpu.atmo.has_sky())
                              : ensure_sky(gpu, ctx, *atmo, recording));
        if (sky_ready) {
            D3D11_RENDER_TARGET_VIEW_DESC rd{};
            target->GetDesc(&rd);
            atmosphere::SkyParams sky;
            sky.yaw_degrees = atmo->sky_yaw;
            sky.exposure = atmo->sky_exposure;
            std::memcpy(sky.tint, atmo->sky_tint, sizeof(sky.tint));
            sky.encode_srgb = atmosphere::format_needs_encode(rd.Format);
            sky_drawn = gpu.atmo.render_sky(ctx, depth_srv, target, camera, sky);
        }
        const auto refresh_color_after_sky = [&] {
            if (!sky_drawn)
                return;
            ComPtr<ID3D11Resource> target_res;
            if (target)
                target->GetResource(&target_res);
            ctx->CopyResource(color_tex, target_res ? target_res.Get() : back_buffer.Get());
        };
        if (!draw_weather) {
            if (draw_wet || plume_count || fog_vol_count) {
                // Wet ground, Stage plumes, or localized fog volumes with Weather Off.
                // splashes and plumes in calm air, without stepping the fluid or drawing
                // precipitation.
                refresh_color_after_sky();
                const bool exporting = !pip && recording && video::wants_fixed_step();
                env::EnvRenderParams wet_render{};
                wet_render.preset = env::AtmospherePreset::Off;
                wet_render.intensity = 0.0f;
                wet_render.density_scale = 1.0f;
                wet_render.wisp_strength = 0.7f;
                wet_render.enable_coating = false;
                wet_render.enable_emitter_plumes = plume_count > 0;
                wet_render.standalone_plumes = plume_count > 0 || fog_vol_count > 0;
                wet_render.wet_ground = draw_wet ? wet_amount : 0.0f;
                wet_render.march_steps = pip ? 32 : (exporting ? 128 : 64);
                // Plumes drift on the replay clock, or on the wall clock with no replay.
                double drift_time = std::max(0.0, time);
                if (plume_count && time < 0.0)
                    drift_time = std::fmod(std::chrono::duration<double>(
                                               std::chrono::steady_clock::now().time_since_epoch())
                                               .count(),
                                           3600.0);
                wet_render.sim_time = static_cast<float>(drift_time);
                wet_render.hero_trails = !settings || settings->hero_tracks;
                wet_render.hero_kickup = true;
                wet_render.high_quality = !settings || settings->quality == weather::Quality::High;
                // Wet ground alone keeps its full-size pass; plumes and fog volumes march like weather.
                wet_render.allow_half_res = (plume_count > 0 || fog_vol_count > 0) && !exporting && !pip;
                wet_render.puddle_reflections =
                    plate == video::Plate::Unspecified || plate == video::Plate::Color;
                // The Effects plates' black / white difference must not see the scene colour.
                wet_render.allow_color_guided_edge = !effects_plate;
                {
                    std::lock_guard<std::mutex> lock(gHeroesMutex);
                    if (time >= 0.0 && gHeroes.time == time) {
                        const uint32_t n = std::min<uint32_t>(
                            gHeroes.count, env::EnvRenderParams::kMaxCoatingHeroes);
                        for (uint32_t i = 0; i < n; ++i)
                            std::memcpy(wet_render.heroes[i], gHeroes.origin[i],
                                        sizeof(wet_render.heroes[i]));
                        wet_render.hero_count = n;
                    }
                }
                if (time >= 0.0) {
                    if (!pip)
                        ensure_trails(gpu, ctx, time, 6.0 * 60.0 + 1.0);
                    wet_render.trails_through = static_cast<float>(
                        std::floor(time / weather::trails::kStep) * weather::trails::kStep);
                }
                gpu.env.render(ctx, color_srv, depth_srv, target, camera,
                               wet_render, gpu.solver, plume_count ? plumes.data() : nullptr,
                               plume_count);
            }
            if (draw_atmo && atmo->fog_on()) {
                atmosphere::FogParams fog;
                std::memcpy(fog.color, atmo->fog_color, sizeof(fog.color));
                fog.alpha = atmo->fog_alpha;
                fog.start = atmo->fog_start;
                fog.end = atmo->fog_end;
                fog.clear_indoors = atmo->fog_clear_indoors;
                if (fog.clear_indoors && gpu.solver.has_grid()) {
                    const env::FluidGridInfo mg = gpu.solver.map_grid_info();
                    fog.air_srv = gpu.solver.air_map_srv();
                    fog.grid_origin[0] = mg.origin_x;
                    fog.grid_origin[1] = mg.origin_y;
                    fog.grid_inv_span[0] =
                        mg.width && mg.cell_units > 0.0f ? 1.0f / (float(mg.width) * mg.cell_units) : 0.0f;
                    fog.grid_inv_span[1] =
                        mg.height && mg.cell_units > 0.0f ? 1.0f / (float(mg.height) * mg.cell_units) : 0.0f;
                }
                gpu.atmo.render_fog(ctx, depth_srv, target, camera, fog);
            }
            if (profiler)
                profiler->end(ctx);
            char text[160];
            if (draw_wet)
                std::snprintf(text, sizeof(text), "wet ground on: %.0f%%, output %ux%u",
                              wet_amount * 100.0f, camera.width, camera.height);
            else if (plume_count)
                std::snprintf(text, sizeof(text), "plumes on: %u, output %ux%u", plume_count,
                              camera.width, camera.height);
            else
                std::snprintf(text, sizeof(text), "atmosphere on: sky %s, fog %.0f%%, output %ux%u",
                              sky_drawn ? "swapped" : (atmo->sky_on() ? "loading" : "map"),
                              atmo->fog_alpha * 100.0f, camera.width, camera.height);
            note(text);
            return;
        }
        refresh_color_after_sky(); // the weather reads the new sky
        weather::Resolved resolved = weather::resolve(*settings);
        if (draw_atmo && atmo->fog_on()) {
            std::memcpy(resolved.render.fog_tint, atmo->fog_color, sizeof(resolved.render.fog_tint));
            resolved.render.fog_tint_alpha = atmo->fog_alpha;
        }
        if (atmo)
            resolved.render.clear_indoors = atmo->fog_clear_indoors;
        // Wet ground rides in the lens rain block's ABI 2 extras (0 when off or unpublished).
        resolved.render.wet_ground = lens_rain_runtime::wet_ground();
        const double start =
            static_cast<double>(block->start_tick) * gTickInterval.load(std::memory_order_relaxed);
        // The shot start anchors the wind's history, so playback, scrubbing and every export
        // frame rate reach the same state at the same replay time.
        // Hero wakes: the heroes where the view saw them at this replay time (none when the
        // shot turns wakes off or the game's player offsets are unavailable).
        std::array<env::FluidBody, env::kMaxFluidBodies> bodies{};
        uint32_t body_count = 0;
        if (settings->hero_wakes) {
            std::lock_guard<std::mutex> lock(gHeroesMutex);
            if (gHeroes.time == time) {
                for (uint32_t i = 0; i < gHeroes.count; ++i) {
                    env::FluidBody& b = bodies[body_count++];
                    std::memcpy(b.world_pos, gHeroes.origin[i], sizeof(b.world_pos));
                    b.radius = kHeroWakeRadius;
                    b.active = 1.0f;
                }
            }
        }
        // The coating leaves the same heroes clean, wakes on or off.
        {
            std::lock_guard<std::mutex> lock(gHeroesMutex);
            if (gHeroes.time == time) {
                const uint32_t n = std::min<uint32_t>(gHeroes.count,
                                                      env::EnvRenderParams::kMaxCoatingHeroes);
                for (uint32_t i = 0; i < n; ++i)
                    std::memcpy(resolved.render.heroes[i], gHeroes.origin[i],
                                sizeof(resolved.render.heroes[i]));
                resolved.render.hero_count = n;
            }
        }
        if (resolved.render.enable_coating && !pip) {
            ensure_drift(gpu, *settings);
            if (gpu.reach_grid != gpu.grid_cpu.get() && gpu.grid_cpu) {
                // The enclosure's farthest tap is 60 u out (EnclosureDir).
                gpu.reach_grid = gpu.grid_cpu.get();
                const auto mask = map_grid::wall_reach_mask(*gpu.grid_cpu, 60.0f);
                if (mask.empty() || !gpu.env.set_wall_reach(gpu.grid_cpu->width,
                                                            gpu.grid_cpu->height, mask.data()))
                    gpu.env.set_wall_reach(0, 0, nullptr); // search everywhere instead
            }
        }
        // A track is filled in six fill-in times after it was walked (kTrailFade).
        if (!pip)
            ensure_trails(gpu, ctx, time, 6.0 * resolved.render.trail_fill_seconds + 1.0);
        static uint32_t logged_heroes = ~0u;
        if (!pip && body_count != logged_heroes) {
            logged_heroes = body_count;
            char text[64];
            std::snprintf(text, sizeof(text), "weather: hero wakes from %u heroes", body_count);
            note(text);
        }
        // A frozen view reads the wind as the main viewport last stepped it.
        if (!pip)
            gpu.solver.step_replay_time(ctx, time, resolved.fluid, bodies.data(), body_count,
                                        plume_count ? plumes.data() : nullptr, plume_count, start);
        if (profiler)
            profiler->mark(ctx);
        resolved.render.sim_time = static_cast<float>(time);
        resolved.render.shot_start_time = static_cast<float>(start);
        resolved.render.trails_through = static_cast<float>(
            std::floor(time / weather::trails::kStep) * weather::trails::kStep);
        resolved.render.coating_growth = weather::coating_growth(*settings, time - start);
        resolved.precipitation.time = time;
        resolved.precipitation.look = env::kShippedPrecipitationLook;
        {
            const float focus = gDofFocusDistance.load(std::memory_order_relaxed);
            const float strength = gDofStrength.load(std::memory_order_relaxed);
            if (focus > 10.0f && strength > 0.0f) {
                resolved.precipitation.focus_distance = focus;
                resolved.precipitation.dof_strength = strength;
            }
        }
        // Fixed-step exports are not real time: march with twice the step budget.
        const auto recorder = video::status().state;
        const bool exporting =
            !pip && (recorder == video::State::starting || recorder == video::State::recording) &&
            video::wants_fixed_step();
        const bool high_quality = settings->quality == weather::Quality::High;
        resolved.render.march_steps = pip ? 32 : (exporting ? 128 : 64);
        // Exports always march at full size; so does a small frozen preview (its own size
        // never reallocates the main viewport's half-resolution target).
        resolved.render.allow_half_res = !exporting && !pip;
        resolved.render.high_quality = high_quality;
        resolved.precipitation.high_quality = high_quality;
        // Puddles mirror the frame only in the full-colour picture; the World and Effects
        // plates keep the sky's sheen, so no plate carries another plate's content.
        resolved.render.puddle_reflections =
            plate == video::Plate::Unspecified || plate == video::Plate::Color;
        // The Effects plates' black / white difference must not see the scene colour.
        resolved.render.allow_color_guided_edge = !effects_plate;
        resolved.render.enable_emitter_plumes = plume_count > 0;
        resolved.render.standalone_plumes = plume_count > 0;
        gpu.env.render(ctx, color_srv, depth_srv, target, camera,
                       resolved.render, gpu.solver, plume_count ? plumes.data() : nullptr,
                       plume_count);
        if (profiler)
            profiler->mark(ctx);
        gpu.precip.render(ctx, depth_srv, target, camera, resolved.precipitation,
                          gpu.solver, color_srv);
        if (draw_atmo && atmo->fog_on()) {
            atmosphere::FogParams fog;
            std::memcpy(fog.color, atmo->fog_color, sizeof(fog.color));
            fog.alpha = atmo->fog_alpha;
            fog.start = atmo->fog_start;
            fog.end = atmo->fog_end;
            fog.clear_indoors = atmo->fog_clear_indoors;
            if (fog.clear_indoors && gpu.solver.has_grid()) {
                const env::FluidGridInfo mg = gpu.solver.map_grid_info();
                fog.air_srv = gpu.solver.air_map_srv();
                fog.grid_origin[0] = mg.origin_x;
                fog.grid_origin[1] = mg.origin_y;
                fog.grid_inv_span[0] =
                    mg.width && mg.cell_units > 0.0f ? 1.0f / (float(mg.width) * mg.cell_units) : 0.0f;
                fog.grid_inv_span[1] =
                    mg.height && mg.cell_units > 0.0f ? 1.0f / (float(mg.height) * mg.cell_units) : 0.0f;
            }
            gpu.atmo.render_fog(ctx, depth_srv, target, camera, fog);
        }
        if (profiler)
            profiler->mark(ctx);
        if (profiler)
            profiler->end(ctx);
        if (!pip)
            maybe_snapshot(device, ctx, back_buffer.Get(), block->sequence);
        char text[160];
        std::snprintf(text, sizeof(text),
                      "weather on: %u view candidates of %zu, scene %ux%u, output %ux%u, map %s",
                      used, count, frame->width, frame->height, camera.width, camera.height,
                      gpu.grid_map.c_str());
        note(text);
    } catch (...) {
        note("weather: render failed");
    }
}

std::uint32_t settings_generation() noexcept {
    static std::shared_ptr<const weather::Wire> seen_weather;
    static std::shared_ptr<const atmosphere::Wire> seen_atmo;
    static std::shared_ptr<const atmosphere::WireExt> seen_atmo_ext;
    static std::shared_ptr<const weather::trails::Wire> seen_trails;
    static std::uint32_t generation = 0;
    bool changed = false;
    const auto note = [&changed](auto& seen, auto now) {
        if (now != seen) {
            seen = std::move(now);
            changed = true;
        }
    };
    note(seen_weather, std::atomic_load(&gBlock));
    note(seen_atmo, std::atomic_load(&gAtmoBlock));
    note(seen_atmo_ext, std::atomic_load(&gAtmoExtBlock));
    note(seen_trails, std::atomic_load(&gTrailsBlock));
    if (changed)
        ++generation;
    return generation;
}

void reclaim_pip_surfaces() noexcept {
    reclaim_pip_copies();
}

std::size_t pip_surface_bytes() noexcept {
    if (!gGpu)
        return 0;
    const auto bytes = [](const ComPtr<ID3D11Texture2D>& texture, const D3D11_TEXTURE2D_DESC& desc) {
        // Every PiP copy is 4 bytes per texel (an 8-bit colour or a 32-bit depth).
        return texture ? std::size_t(desc.Width) * desc.Height * 4u : std::size_t(0);
    };
    return bytes(gGpu->pip_color, gGpu->pip_color_desc) +
           bytes(gGpu->pip_depth, gGpu->pip_depth_desc);
}

void release() noexcept {
    gIdleFrames = 0;
    gGpu.reset();
    gProbe.reset();
    publish_probe(false, nullptr, 0);
    clear_surface_snapshot();
}

void set_dof_optics(float focus_distance, float dof_strength) noexcept {
    gDofFocusDistance.store(focus_distance, std::memory_order_relaxed);
    gDofStrength.store(dof_strength, std::memory_order_relaxed);
}

const char* status() noexcept {
    static thread_local char copy[sizeof(gStatus)];
    std::lock_guard<std::mutex> lock(gStatusMutex);
    std::memcpy(copy, gStatus, sizeof(copy));
    return copy;
}

} // namespace dolly::weather_runtime
