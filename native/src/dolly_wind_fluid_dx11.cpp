// DX11 Compute 2D Stable Fluids Wind Solver.
//
// Fluid solver architecture, Voronoi FoamLace lifting, Catmull-Rom density
// advection, roof-escape divergence scaling, and 3D Perlin-Worley noise are
// adapted from Wockstajit/SourceMVM under the MIT License:
//   Copyright (c) 2021 advancedfx.org
//   Copyright (c) 2026 Wockstajit (SOURCE:MVM)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.

#include "dolly_wind_fluid_dx11.hpp"

#include "dolly_shader_cache.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <thread>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace dolly::env {
using Microsoft::WRL::ComPtr;

namespace {

inline uint32_t noise_hash(int x, int y, int z, uint32_t seed) noexcept {
    uint32_t h = static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^
                 static_cast<uint32_t>(z) * 83492791u ^ seed * 2654435761u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return h;
}

inline float noise_unit(uint32_t h) noexcept {
    return static_cast<float>(h & 0xffffffu) / 16777216.0f;
}

inline int wrap_period(int v, int period) noexcept {
    return ((v % period) + period) % period;
}

inline float tiled_value(float px, float py, float pz, int period, uint32_t seed) noexcept {
    const float x = px * period, y = py * period, z = pz * period;
    const int ix = static_cast<int>(std::floor(x));
    const int iy = static_cast<int>(std::floor(y));
    const int iz = static_cast<int>(std::floor(z));
    const auto smooth = [](float t) { return t * t * (3.0f - 2.0f * t); };
    const float fx = smooth(x - ix), fy = smooth(y - iy), fz = smooth(z - iz);
    const auto at = [&](int dx, int dy, int dz) {
        return noise_unit(noise_hash(wrap_period(ix + dx, period), wrap_period(iy + dy, period),
                                     wrap_period(iz + dz, period), seed));
    };
    const auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
    return lerp(lerp(lerp(at(0, 0, 0), at(1, 0, 0), fx), lerp(at(0, 1, 0), at(1, 1, 0), fx), fy),
                lerp(lerp(at(0, 0, 1), at(1, 0, 1), fx), lerp(at(0, 1, 1), at(1, 1, 1), fx), fy),
                fz);
}

inline float tiled_worley(float px, float py, float pz, int period, uint32_t seed) noexcept {
    const float x = px * period, y = py * period, z = pz * period;
    const int ix = static_cast<int>(std::floor(x));
    const int iy = static_cast<int>(std::floor(y));
    const int iz = static_cast<int>(std::floor(z));
    float best = 9.0f;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int cx = ix + dx, cy = iy + dy, cz = iz + dz;
                const uint32_t h = noise_hash(wrap_period(cx, period), wrap_period(cy, period),
                                              wrap_period(cz, period), seed);
                const float fx = cx + noise_unit(h) - x;
                const float fy = cy + noise_unit(h * 747796405u + 1u) - y;
                const float fz = cz + noise_unit(h * 2891336453u + 7u) - z;
                best = std::min(best, fx * fx + fy * fy + fz * fz);
            }
        }
    }
    return 1.0f - std::min(std::sqrt(best), 1.0f);
}

// -----------------------------------------------------------------------------
// HLSL Stable Fluids Compute Shaders (cs_5_0, 8x8x1 threads)
// Adapted from SourceMVM EnvironmentWindFluidShaders.h (MIT License) with
// first-class support for up to 16 world-placed directional emitters.

struct EmitterGPU {
    float pos_radius[4];
    float dir_speed[4];
    float color_density[4];
    float cone_height_active[4];
};

struct WindStepConstants {
    float step_info[4];
    float wind_info[4];
    float grid_info[4];
    float body_info[4];
    float style_info[4];
    float map_scale_info[4];
    float bodies[kMaxFluidBodies][4];
    float body_velocity[kMaxFluidBodies][4];
    EmitterGPU emitters[kMaxFluidEmitters];
};
static_assert(sizeof(WindStepConstants) % 16 == 0, "CB must be 16-byte aligned");

enum ShaderEntry {
    kCurl = 0,
    kForce,
    kAdvect,
    kDivergence,
    kJacobi,
    kProject,
    kBlend,
    kEntryCount
};
constexpr const char* kEntryNames[kEntryCount] = {"Curl",   "Force",   "Advect", "Divergence",
                                                  "Jacobi", "Project", "Blend"};

constexpr double kTickRate = 60.0;
constexpr int64_t kPrewarmTicks = 120;
constexpr int64_t kMaxCatchupTicks = 7200;
constexpr int kMaxCheckpoints = 16;
constexpr int kSparseCheckpointStart = 1;
constexpr int kSparseCheckpointCount = 8;
constexpr int64_t kInitialSparseStride = 150; // 2.5 s -> doubles to 5 s, 10 s, 20 s
constexpr int64_t kDenseCheckpointStride = 30; // 0.5 s recent scrub granularity

inline uint64_t fnv1a_bytes(uint64_t h, const void* data, size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

inline uint64_t hash_canonical_state(const FluidGridInfo& grid, const WindFluidParams& params,
                                     const DirectionalEmitter* emitters,
                                     uint32_t emitter_count) noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_bytes(h, &grid.width, sizeof(grid.width));
    h = fnv1a_bytes(h, &grid.height, sizeof(grid.height));
    h = fnv1a_bytes(h, &grid.origin_x, sizeof(grid.origin_x));
    h = fnv1a_bytes(h, &grid.origin_y, sizeof(grid.origin_y));
    h = fnv1a_bytes(h, &grid.cell_units, sizeof(grid.cell_units));
    const float pf[] = {params.wind_x,          params.wind_y,
                        params.swirl_strength,  params.wind_relax_seconds,
                        params.carry_decay_seconds, params.gust_strength,
                        params.intensity};
    h = fnv1a_bytes(h, pf, sizeof(pf));
    const int ji = params.jacobi_iterations;
    const uint8_t wc = params.enable_world_collision ? 1u : 0u;
    h = fnv1a_bytes(h, &ji, sizeof(ji));
    h = fnv1a_bytes(h, &wc, sizeof(wc));
    const uint32_t n = emitters ? std::min(emitter_count, kMaxFluidEmitters) : 0u;
    h = fnv1a_bytes(h, &n, sizeof(n));
    for (uint32_t i = 0; i < n; ++i) {
        const auto& e = emitters[i];
        const float ef[] = {e.world_pos[0], e.world_pos[1], e.world_pos[2], e.radius,
                            e.dir_norm[0],  e.dir_norm[1],  e.dir_norm[2],  e.jet_speed,
                            e.color[0],     e.color[1],     e.color[2],     e.density,
                            e.cone_cos,     e.height_min,   e.height_max,   e.active_weight};
        h = fnv1a_bytes(h, ef, sizeof(ef));
    }
    return h;
}

struct FluidCheckpoint {
    ComPtr<ID3D11Texture2D> fluid;
    ComPtr<ID3D11Texture2D> pressure;
    int64_t tick = 0;
    int64_t reset_tick = 0;
    uint64_t state_hash = 0;
    bool valid = false;

    void reset() {
        fluid.Reset();
        pressure.Reset();
        valid = false;
    }
};

struct ComputeSurface {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;

    void reset() {
        uav.Reset();
        srv.Reset();
        texture.Reset();
    }
};

inline float half_to_float(uint16_t h) noexcept {
    const uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t f = 0;
    if (exp == 0) {
        if (mant == 0) {
            f = sign;
        } else {
            uint32_t m = mant;
            uint32_t e = 127 - 14;
            while ((m & 0x0400u) == 0) {
                m <<= 1;
                --e;
            }
            m &= 0x03FFu;
            f = sign | (e << 23) | (m << 13);
        }
    } else if (exp == 31) {
        f = sign | 0x7F800000u | (mant << 13);
    } else {
        f = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &f, sizeof(out));
    return out;
}

}

namespace {
void gust_noise_slices(int size, int z0, int z1, uint8_t* out) noexcept {
    const float inv_n = 1.0f / static_cast<float>(size);
    for (int z = z0; z < z1; ++z) {
        const float pz = (static_cast<float>(z) + 0.5f) * inv_n;
        for (int y = 0; y < size; ++y) {
            const float py = (static_cast<float>(y) + 0.5f) * inv_n;
            for (int x = 0; x < size; ++x) {
                const float px = (static_cast<float>(x) + 0.5f) * inv_n;
                const float billow =
                    tiled_value(px, py, pz, 4, 1) * 0.53f + tiled_value(px, py, pz, 8, 2) * 0.27f +
                    tiled_value(px, py, pz, 16, 3) * 0.13f + tiled_value(px, py, pz, 32, 4) * 0.07f;
                const float cells = tiled_worley(px, py, pz, 4, 5) * 0.625f +
                                    tiled_worley(px, py, pz, 8, 6) * 0.25f +
                                    tiled_worley(px, py, pz, 16, 7) * 0.125f;
                float v = cells + billow * (1.0f - cells);
                v = std::clamp((v - 0.45f) / 0.50f, 0.0f, 1.0f);
                out[(static_cast<size_t>(z) * size + y) * size + x] =
                    static_cast<uint8_t>(v * 255.0f + 0.5f);
            }
        }
    }
}

// SHA-256 of generate_gust_noise_volume(64): the disk copy must match it exactly.
constexpr uint8_t kGustNoise64Sha256[32] = {
    0xf2, 0xea, 0x2a, 0x0c, 0x07, 0xc8, 0x29, 0xd0, 0xac, 0xd8, 0xd1, 0xba,
    0x30, 0xe3, 0x56, 0xbc, 0xd7, 0x10, 0x89, 0x26, 0x51, 0xc0, 0x87, 0x18,
    0x83, 0xa8, 0x4d, 0xe0, 0x96, 0x94, 0xae, 0x4a};
constexpr int kGustNoiseSize = 64;
constexpr wchar_t kGustNoiseFile[] = L"gust_noise_64_v1.bin";

std::mutex gGustNoiseMutex;
std::shared_ptr<const std::vector<uint8_t>> gGustNoise;

bool gust_noise_matches(const std::vector<uint8_t>& voxels) noexcept {
    uint8_t digest[32];
    return voxels.size() == size_t(kGustNoiseSize) * kGustNoiseSize * kGustNoiseSize &&
           shaders::sha256(voxels.data(), voxels.size(), digest) &&
           std::memcmp(digest, kGustNoise64Sha256, 32) == 0;
}

std::filesystem::path gust_noise_path() {
    const auto dir = shaders::disk_cache_directory();
    return dir.empty() ? dir : dir / kGustNoiseFile;
}

bool read_gust_noise(std::vector<uint8_t>& out) {
    const auto path = gust_noise_path();
    if (path.empty())
        return false;
    struct ScopedHandle {
        HANDLE h = INVALID_HANDLE_VALUE;
        ~ScopedHandle() {
            if (h != INVALID_HANDLE_VALUE)
                CloseHandle(h);
        }
    };
    ScopedHandle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (file.h == INVALID_HANDLE_VALUE)
        return false;
    out.assign(size_t(kGustNoiseSize) * kGustNoiseSize * kGustNoiseSize, 0u);
    DWORD got = 0;
    LARGE_INTEGER size{};
    const bool read = GetFileSizeEx(file.h, &size) && size.QuadPart == LONGLONG(out.size()) &&
                      ReadFile(file.h, out.data(), DWORD(out.size()), &got, nullptr) &&
                      got == out.size();
    if (read && gust_noise_matches(out))
        return true;
    DeleteFileW(path.c_str());
    return false;
}

void write_gust_noise(const std::vector<uint8_t>& voxels) noexcept {
    try {
        const auto path = gust_noise_path();
        if (path.empty())
            return;
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        const std::wstring tmp = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) +
                                 L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
        HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return;
        DWORD wrote = 0;
        const bool ok = WriteFile(file, voxels.data(), DWORD(voxels.size()), &wrote, nullptr) &&
                        wrote == voxels.size() && FlushFileBuffers(file);
        CloseHandle(file);
        if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(),
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            DeleteFileW(tmp.c_str());
    } catch (...) {
    }
}
}

std::vector<uint8_t> generate_gust_noise_volume(int size) {
    std::vector<uint8_t> out;
    if (size < 4)
        return out;
    out.resize(static_cast<size_t>(size) * static_cast<size_t>(size) * static_cast<size_t>(size));
    const unsigned hw = std::thread::hardware_concurrency();
    const int workers = std::clamp(static_cast<int>(hw ? hw : 1u), 1, std::min(8, size));
    std::vector<std::thread> threads;
    const auto range = [&](int i) {
        return std::make_pair(size * i / workers, size * (i + 1) / workers);
    };
    for (int i = 1; i < workers; ++i) {
        try {
            const auto r = range(i);
            threads.emplace_back(gust_noise_slices, size, r.first, r.second, out.data());
        } catch (...) {
            const auto r = range(i);
            gust_noise_slices(size, r.first, r.second, out.data());
        }
    }
    const auto first = range(0);
    gust_noise_slices(size, first.first, first.second, out.data());
    for (auto& t : threads)
        t.join();
    return out;
}

const uint8_t* gust_noise_64_sha256() noexcept {
    return kGustNoise64Sha256;
}

std::shared_ptr<const std::vector<uint8_t>> gust_noise_volume_64() noexcept {
    try {
        std::lock_guard<std::mutex> lock(gGustNoiseMutex);
        if (gGustNoise)
            return gGustNoise;
        auto voxels = std::make_shared<std::vector<uint8_t>>();
        if (!read_gust_noise(*voxels)) {
            *voxels = generate_gust_noise_volume(kGustNoiseSize);
            if (gust_noise_matches(*voxels))
                write_gust_noise(*voxels);
        }
        gGustNoise = voxels;
        return gGustNoise;
    } catch (...) {
        return nullptr;
    }
}

ReplayFluidClock::Advance ReplayFluidClock::tick(double replay_time) noexcept {
    Advance a{};
    if (!std::isfinite(replay_time))
        return a;
    if (!initialized) {
        initialized = true;
        last_time = replay_time;
        a.reset = true;
        return a;
    }
    const double delta = replay_time - last_time;
    if (delta == 0.0)
        return a;
    if (delta < 0.0 || delta > seek_jump_threshold) {
        last_time = replay_time;
        a.reset = true;
        return a;
    }
    last_time = replay_time;
    a.dt_total = static_cast<float>(delta);
    const int needed = static_cast<int>(std::ceil(a.dt_total / std::max(max_substep, 1e-4f)));
    a.steps = std::clamp(needed, 1, std::max(1, max_steps_per_frame));
    return a;
}

struct WindFluidSolverDX11::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11ComputeShader> shaders[kEntryCount];
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> linear_clamp;

    ComputeSurface fluid[2];
    ComputeSurface pressure[2];
    ComputeSurface scalar;
    ComputeSurface previous;
    ComputeSurface blended;

    ComPtr<ID3D11Texture2D> air_map_tex;
    ComPtr<ID3D11ShaderResourceView> air_map_srv;
    ComPtr<ID3D11Texture2D> tops_tex;
    ComPtr<ID3D11ShaderResourceView> tops_srv;
    ComPtr<ID3D11Texture2D> street_z_tex;
    ComPtr<ID3D11ShaderResourceView> street_z_srv;
    ComPtr<ID3D11Texture2D> floor_z_tex;
    ComPtr<ID3D11ShaderResourceView> floor_z_srv;
    ComPtr<ID3D11Texture3D> noise_3d_tex;
    ComPtr<ID3D11ShaderResourceView> noise_3d_srv;

    FluidGridInfo sim_grid;
    FluidGridInfo map_grid;
    std::vector<uint8_t> cached_air_map;
    int current_fluid = 0;
    int current_pressure = 0;
    uint32_t steps = 0;
    bool initialized = false;
    bool fluid_valid = false;
    bool blend_valid = false;
    int64_t tick = 0;
    int64_t reset_tick = 0;
    int64_t anchor_tick = -1;
    bool re_anchored = false;
    ReplayFluidClock clock;

    FluidCheckpoint checkpoints[kMaxCheckpoints];
    int checkpoint_limit = kMaxCheckpoints;
    int64_t sparse_stride = kInitialSparseStride;
    int dense_cursor = 0;
    uint64_t checkpoint_hash = 0;
    bool checkpoint_trajectory_clean = false;

    void invalidate_checkpoints() noexcept {
        for (auto& cp : checkpoints)
            cp.valid = false;
        sparse_stride = kInitialSparseStride;
        dense_cursor = 0;
        checkpoint_trajectory_clean = false;
    }

    void release_checkpoints() noexcept {
        for (auto& cp : checkpoints)
            cp.reset();
        sparse_stride = kInitialSparseStride;
        dense_cursor = 0;
        checkpoint_trajectory_clean = false;
    }

    bool ensure_checkpoint_textures(FluidCheckpoint& cp) {
        if (cp.fluid && cp.pressure)
            return true;
        D3D11_TEXTURE2D_DESC fd{};
        fd.Width = sim_grid.width;
        fd.Height = sim_grid.height;
        fd.MipLevels = 1;
        fd.ArraySize = 1;
        fd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        fd.SampleDesc.Count = 1;
        fd.Usage = D3D11_USAGE_DEFAULT;
        D3D11_TEXTURE2D_DESC pd = fd;
        pd.Format = DXGI_FORMAT_R32_FLOAT;
        if (FAILED(device->CreateTexture2D(&fd, nullptr, &cp.fluid)) ||
            FAILED(device->CreateTexture2D(&pd, nullptr, &cp.pressure))) {
            cp.reset();
            return false;
        }
        return true;
    }

    void save_checkpoint(ID3D11DeviceContext* ctx, int slot, int64_t t, int64_t rtick,
                         uint64_t state_hash) {
        if (slot < 0 || slot >= checkpoint_limit)
            return;
        auto& cp = checkpoints[slot];
        if (!ensure_checkpoint_textures(cp))
            return;
        ctx->CopyResource(cp.fluid.Get(), fluid[current_fluid].texture.Get());
        ctx->CopyResource(cp.pressure.Get(), pressure[current_pressure].texture.Get());
        cp.tick = t;
        cp.reset_tick = rtick;
        cp.state_hash = state_hash;
        cp.valid = true;
    }

    int find_best_checkpoint(int64_t target_max_tick, int64_t rtick,
                             uint64_t state_hash) const noexcept {
        int best = -1;
        int64_t best_tick = -1;
        for (int i = 0; i < checkpoint_limit; ++i) {
            const auto& cp = checkpoints[i];
            if (!cp.valid || cp.reset_tick != rtick || cp.state_hash != state_hash ||
                cp.tick > target_max_tick)
                continue;
            if (best < 0 || cp.tick > best_tick) {
                best = i;
                best_tick = cp.tick;
            }
        }
        return best;
    }

    bool has_checkpoint_at(int64_t t, int64_t rtick, uint64_t state_hash) const noexcept {
        for (int i = 0; i < checkpoint_limit; ++i) {
            const auto& cp = checkpoints[i];
            if (cp.valid && cp.tick == t && cp.reset_tick == rtick && cp.state_hash == state_hash)
                return true;
        }
        return false;
    }

    void maybe_record_checkpoint(ID3D11DeviceContext* ctx, int64_t base_tick, int64_t rtick,
                                 uint64_t state_hash) {
        if (tick < base_tick || has_checkpoint_at(tick, rtick, state_hash))
            return;
        const int64_t rel = tick - base_tick;
        if (rel == 0) {
            save_checkpoint(ctx, 0, tick, rtick, state_hash);
            return;
        }
        const int sparse_count = std::min(kSparseCheckpointCount, std::max(0, checkpoint_limit - 1));
        if (sparse_count > 0 && (rel % sparse_stride) == 0) {
            // Find a free sparse slot; if full, double the sparse stride and evict
            // odd-aligned milestones so sparse coverage stays uniform across long shots.
            int free_slot = -1;
            for (int i = 0; i < sparse_count; ++i) {
                const int s = kSparseCheckpointStart + i;
                if (!checkpoints[s].valid || checkpoints[s].reset_tick != rtick ||
                    checkpoints[s].state_hash != state_hash) {
                    free_slot = s;
                    break;
                }
            }
            if (free_slot < 0) {
                sparse_stride *= 2;
                for (int i = 0; i < sparse_count; ++i) {
                    const int s = kSparseCheckpointStart + i;
                    const int64_t cp_rel = checkpoints[s].tick - base_tick;
                    if (cp_rel <= 0 || (cp_rel % sparse_stride) != 0) {
                        checkpoints[s].valid = false;
                        if (free_slot < 0)
                            free_slot = s;
                    }
                }
            }
            if (free_slot >= 0 && (rel % sparse_stride) == 0) {
                save_checkpoint(ctx, free_slot, tick, rtick, state_hash);
                return;
            }
        }
        const int dense_start = kSparseCheckpointStart + sparse_count;
        const int dense_count = std::max(0, checkpoint_limit - dense_start);
        if (dense_count > 0 && (rel % kDenseCheckpointStride) == 0) {
            const int slot = dense_start + (dense_cursor % dense_count);
            ++dense_cursor;
            save_checkpoint(ctx, slot, tick, rtick, state_hash);
        }
    }

    bool make_surface(uint32_t w, uint32_t h, DXGI_FORMAT fmt, ComputeSurface& out) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = fmt;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        return SUCCEEDED(device->CreateTexture2D(&d, nullptr, &out.texture)) &&
               SUCCEEDED(device->CreateShaderResourceView(out.texture.Get(), nullptr, &out.srv)) &&
               SUCCEEDED(device->CreateUnorderedAccessView(out.texture.Get(), nullptr, &out.uav));
    }

    void dispatch(ID3D11DeviceContext* ctx, ShaderEntry entry, ID3D11ShaderResourceView* in0,
                  ID3D11ShaderResourceView* in1, ID3D11ShaderResourceView* in2,
                  ID3D11UnorderedAccessView* out0, ID3D11UnorderedAccessView* out1) {
        ID3D11ShaderResourceView* srvs[4] = {in0, in1, in2, air_map_srv.Get()};
        ID3D11UnorderedAccessView* uavs[2] = {out0, out1};
        ctx->CSSetShader(shaders[entry].Get(), nullptr, 0);
        ctx->CSSetShaderResources(0, 4, srvs);
        ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        ctx->Dispatch((sim_grid.width + 7u) / 8u, (sim_grid.height + 7u) / 8u, 1u);

        ID3D11ShaderResourceView* null_srvs[4] = {};
        ID3D11UnorderedAccessView* null_uavs[2] = {};
        ctx->CSSetShaderResources(0, 4, null_srvs);
        ctx->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);
    }

    void fill_constants(WindStepConstants& cb, float dt, double sim_time,
                        const WindFluidParams& params, const FluidBody* bodies, uint32_t body_count,
                        const DirectionalEmitter* emitters, uint32_t emitter_count) const {
        std::memset(&cb, 0, sizeof(cb));
        cb.step_info[0] = dt;
        cb.step_info[1] = sim_grid.cell_units;
        cb.step_info[2] = static_cast<float>(std::fmod(std::max(0.0, sim_time), 10000.0));
        cb.step_info[3] = params.swirl_strength;

        const float wind_spd =
            std::sqrt(params.wind_x * params.wind_x + params.wind_y * params.wind_y);
        cb.wind_info[0] = params.wind_x;
        cb.wind_info[1] = params.wind_y;
        cb.wind_info[2] = 220.0f + 1.5f * wind_spd;
        cb.wind_info[3] = 1.0f - std::exp(-dt / std::max(params.wind_relax_seconds, 0.05f));

        cb.grid_info[0] = sim_grid.origin_x;
        cb.grid_info[1] = sim_grid.origin_y;
        cb.grid_info[2] = static_cast<float>(sim_grid.width);
        cb.grid_info[3] = static_cast<float>(sim_grid.height);

        const uint32_t clamped_bodies =
            (params.enable_hero_wakes && bodies) ? std::min(body_count, kMaxFluidBodies) : 0u;
        const uint32_t clamped_emitters =
            emitters ? std::min(emitter_count, kMaxFluidEmitters) : 0u;

        cb.body_info[0] = static_cast<float>(clamped_bodies);
        cb.body_info[1] = (params.enable_world_collision && air_map_srv) ? 1.0f : 0.0f;
        cb.body_info[2] = std::exp(-dt / std::max(params.carry_decay_seconds, 0.1f));
        cb.body_info[3] = static_cast<float>(clamped_emitters);

        cb.style_info[0] = std::max(0.0f, params.gust_strength);
        cb.style_info[1] = std::max(0.0f, params.intensity);
        cb.style_info[2] = map_grid.origin_x;
        cb.style_info[3] = map_grid.origin_y;

        cb.map_scale_info[0] = 1.0f / (static_cast<float>(map_grid.width) * map_grid.cell_units);
        cb.map_scale_info[1] = 1.0f / (static_cast<float>(map_grid.height) * map_grid.cell_units);

        for (uint32_t i = 0; i < clamped_bodies; ++i) {
            cb.bodies[i][0] = bodies[i].world_pos[0];
            cb.bodies[i][1] = bodies[i].world_pos[1];
            cb.bodies[i][2] = std::max(bodies[i].radius, sim_grid.cell_units * 1.25f);
            cb.bodies[i][3] = bodies[i].active;
            cb.body_velocity[i][0] = bodies[i].velocity[0];
            cb.body_velocity[i][1] = bodies[i].velocity[1];
        }

        for (uint32_t i = 0; i < clamped_emitters; ++i) {
            auto& dst = cb.emitters[i];
            const auto& src = emitters[i];
            dst.pos_radius[0] = src.world_pos[0];
            dst.pos_radius[1] = src.world_pos[1];
            dst.pos_radius[2] = src.world_pos[2];
            dst.pos_radius[3] = src.radius;
            dst.dir_speed[0] = src.dir_norm[0];
            dst.dir_speed[1] = src.dir_norm[1];
            dst.dir_speed[2] = src.dir_norm[2];
            dst.dir_speed[3] = src.jet_speed;
            dst.color_density[0] = src.color[0];
            dst.color_density[1] = src.color[1];
            dst.color_density[2] = src.color[2];
            dst.color_density[3] = src.density;
            dst.cone_height_active[0] = src.cone_cos;
            dst.cone_height_active[1] = src.height_min;
            dst.cone_height_active[2] = src.height_max;
            dst.cone_height_active[3] = src.active_weight;
        }
    }

    void run_one_step(ID3D11DeviceContext* ctx, int jacobi_iters) {
        ID3D11Buffer* cbs[1] = {constants.Get()};
        ID3D11SamplerState* samps[1] = {linear_clamp.Get()};
        ctx->CSSetConstantBuffers(0, 1, cbs);
        ctx->CSSetSamplers(0, 1, samps);

        auto swap_fluid = [&] { current_fluid = 1 - current_fluid; };
        auto in_f = [&] { return fluid[current_fluid].srv.Get(); };
        auto out_f = [&] { return fluid[1 - current_fluid].uav.Get(); };

        dispatch(ctx, kCurl, in_f(), nullptr, nullptr, nullptr, scalar.uav.Get());
        dispatch(ctx, kForce, in_f(), scalar.srv.Get(), nullptr, out_f(), nullptr);
        swap_fluid();
        dispatch(ctx, kAdvect, in_f(), nullptr, nullptr, out_f(), nullptr);
        swap_fluid();
        dispatch(ctx, kDivergence, in_f(), nullptr, nullptr, nullptr, scalar.uav.Get());

        const int iters = std::clamp(jacobi_iters, 4, 60);
        for (int j = 0; j < iters; ++j) {
            const int next_p = 1 - current_pressure;
            dispatch(ctx, kJacobi, nullptr, scalar.srv.Get(), pressure[current_pressure].srv.Get(),
                     nullptr, pressure[next_p].uav.Get());
            current_pressure = next_p;
        }

        dispatch(ctx, kProject, in_f(), nullptr, pressure[current_pressure].srv.Get(), out_f(),
                 nullptr);
        swap_fluid();
        ++steps;

        ID3D11Buffer* null_cb[1] = {};
        ID3D11SamplerState* null_samp[1] = {};
        ctx->CSSetShader(nullptr, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, null_cb);
        ctx->CSSetSamplers(0, 1, null_samp);
    }
};

WindFluidSolverDX11::WindFluidSolverDX11() : impl_(std::make_unique<Impl>()) {}
WindFluidSolverDX11::~WindFluidSolverDX11() = default;

namespace {
shaders::ShaderRequest fluid_request(int entry) {
    return shaders::make_request(shaders::Source::WindFluid, kEntryNames[entry], "cs_5_0",
                                 shaders::kFlagsStrictO3);
}
std::atomic<bool> gFluidPrecompiled{false};
}

void WindFluidSolverDX11::precompile() noexcept {
    try {
        shaders::ShaderRequest requests[kEntryCount];
        for (int i = 0; i < kEntryCount; ++i)
            requests[i] = fluid_request(i);
        shaders::precompile_batch(requests, kEntryCount);
    } catch (...) {
    }
    gFluidPrecompiled.store(true);
}

bool WindFluidSolverDX11::precompiled() noexcept {
    return gFluidPrecompiled.load();
}

void WindFluidSolverDX11::precompute_gust_noise() noexcept {
    gust_noise_volume_64();
}

bool WindFluidSolverDX11::initialize(ID3D11Device* device, std::string* out_error) {
    shutdown();
    if (!device) {
        if (out_error)
            *out_error = "null D3D11 device";
        return false;
    }
    impl_->device = device;

    for (int i = 0; i < kEntryCount; ++i) {
        std::string error;
        if (!shaders::create_compute_shader(device, fluid_request(i), &impl_->shaders[i], &error)) {
            if (out_error)
                *out_error = std::string("compute shader ") + kEntryNames[i] + ": " + error;
            shutdown();
            return false;
        }
    }

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(WindStepConstants);
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&cb, nullptr, &impl_->constants))) {
        if (out_error)
            *out_error = "CreateBuffer failed for WindStepConstants";
        shutdown();
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &impl_->linear_clamp))) {
        if (out_error)
            *out_error = "CreateSamplerState failed";
        shutdown();
        return false;
    }

    constexpr int kNoiseSize = 64;
    const auto noise = gust_noise_volume_64();
    if (!noise || noise->size() != size_t(kNoiseSize) * kNoiseSize * kNoiseSize) {
        if (out_error)
            *out_error = "the 64^3 Perlin-Worley noise volume could not be built";
        shutdown();
        return false;
    }
    const std::vector<uint8_t>& voxels = *noise;
    D3D11_TEXTURE3D_DESC td3{};
    td3.Width = td3.Height = td3.Depth = static_cast<UINT>(kNoiseSize);
    td3.MipLevels = 1;
    td3.Format = DXGI_FORMAT_R8_UNORM;
    td3.Usage = D3D11_USAGE_IMMUTABLE;
    td3.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init3{};
    init3.pSysMem = voxels.data();
    init3.SysMemPitch = static_cast<UINT>(kNoiseSize);
    init3.SysMemSlicePitch = static_cast<UINT>(kNoiseSize * kNoiseSize);
    if (FAILED(device->CreateTexture3D(&td3, &init3, &impl_->noise_3d_tex)) ||
        FAILED(device->CreateShaderResourceView(impl_->noise_3d_tex.Get(), nullptr,
                                                &impl_->noise_3d_srv))) {
        if (out_error)
            *out_error = "CreateTexture3D failed for 64^3 Perlin-Worley noise";
        shutdown();
        return false;
    }

    impl_->initialized = true;
    return true;
}

void WindFluidSolverDX11::shutdown() {
    impl_ = std::make_unique<Impl>();
}

bool WindFluidSolverDX11::upload_map_grid(const map_grid::MapGrid& grid, uint32_t sim_resolution,
                                          std::string* out_error) {
    if (!impl_->initialized || !impl_->device) {
        if (out_error)
            *out_error = "solver not initialized";
        return false;
    }
    if (!grid.valid()) {
        if (out_error)
            *out_error = "invalid MapGrid";
        return false;
    }

    const uint32_t mw = grid.width;
    const uint32_t mh = grid.height;
    const uint32_t sw = (sim_resolution >= 32u) ? std::min(sim_resolution, 1024u) : mw;
    const uint32_t sh = (sim_resolution >= 32u) ? std::min(sim_resolution, 1024u) : mh;

    const auto upload_2d = [&](DXGI_FORMAT fmt, const void* src_data, UINT pitch,
                               ComPtr<ID3D11Texture2D>& tex,
                               ComPtr<ID3D11ShaderResourceView>& srv) -> bool {
        tex.Reset();
        srv.Reset();
        D3D11_TEXTURE2D_DESC d{};
        d.Width = mw;
        d.Height = mh;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = fmt;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_IMMUTABLE;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{src_data, pitch, 0};
        return SUCCEEDED(impl_->device->CreateTexture2D(&d, &init, &tex)) &&
               SUCCEEDED(impl_->device->CreateShaderResourceView(tex.Get(), nullptr, &srv));
    };

    float floor_lo = 1e30f, floor_hi = -1e30f;
    for (std::size_t i = 0; i < grid.street_z.size(); ++i) {
        floor_lo = std::min(floor_lo, grid.street_z[i]);
        floor_hi = std::max(floor_hi, grid.street_z[i]);
        for (float f : grid.floor_z[i])
            if (f > map_grid::kNoFloorZ * 0.5f) {
                floor_lo = std::min(floor_lo, f);
                floor_hi = std::max(floor_hi, f);
            }
    }
    if (!(floor_lo <= floor_hi))
        floor_lo = floor_hi = 0.0f;
    const float floor_span = std::max(floor_hi - floor_lo, 1e-3f);
    std::vector<uint16_t> floors(grid.floor_z.size() * map_grid::kFloorLayers, 0);
    for (std::size_t i = 0; i < grid.floor_z.size(); ++i)
        for (int k = 0; k < map_grid::kFloorLayers; ++k) {
            const float f = grid.floor_z[i][k];
            if (f > map_grid::kNoFloorZ * 0.5f)
                floors[i * map_grid::kFloorLayers + k] = static_cast<uint16_t>(
                    1 +
                    std::lround(std::clamp((f - floor_lo) / floor_span, 0.0f, 1.0f) * 65534.0f));
        }

    if (!upload_2d(DXGI_FORMAT_R8_UNORM, grid.air_map.data(), mw, impl_->air_map_tex,
                   impl_->air_map_srv) ||
        !upload_2d(DXGI_FORMAT_R32_FLOAT, grid.tops.data(), mw * sizeof(float), impl_->tops_tex,
                   impl_->tops_srv) ||
        !upload_2d(DXGI_FORMAT_R32_FLOAT, grid.street_z.data(), mw * sizeof(float),
                   impl_->street_z_tex, impl_->street_z_srv) ||
        !upload_2d(DXGI_FORMAT_R16G16B16A16_UNORM, floors.data(),
                   mw * sizeof(uint16_t) * map_grid::kFloorLayers, impl_->floor_z_tex,
                   impl_->floor_z_srv)) {
        if (out_error)
            *out_error = "failed uploading MapGrid DX11 textures";
        return false;
    }

    for (auto& s : impl_->fluid)
        s.reset();
    for (auto& p : impl_->pressure)
        p.reset();
    impl_->scalar.reset();
    impl_->previous.reset();
    impl_->blended.reset();
    impl_->release_checkpoints();
    impl_->checkpoint_limit = (sw <= 256u && sh <= 256u) ? kMaxCheckpoints : 8;

    if (!impl_->make_surface(sw, sh, DXGI_FORMAT_R16G16B16A16_FLOAT, impl_->fluid[0]) ||
        !impl_->make_surface(sw, sh, DXGI_FORMAT_R16G16B16A16_FLOAT, impl_->fluid[1]) ||
        !impl_->make_surface(sw, sh, DXGI_FORMAT_R32_FLOAT, impl_->pressure[0]) ||
        !impl_->make_surface(sw, sh, DXGI_FORMAT_R32_FLOAT, impl_->pressure[1]) ||
        !impl_->make_surface(sw, sh, DXGI_FORMAT_R32_FLOAT, impl_->scalar) ||
        !impl_->make_surface(sw, sh, DXGI_FORMAT_R16G16B16A16_FLOAT, impl_->previous) ||
        !impl_->make_surface(sw, sh, DXGI_FORMAT_R16G16B16A16_FLOAT, impl_->blended)) {
        if (out_error)
            *out_error = "failed allocating fluid compute surfaces";
        return false;
    }

    impl_->map_grid = {mw, mh, grid.origin_x, grid.origin_y, grid.cell_units};
    impl_->map_grid.floor_min = floor_lo;
    impl_->map_grid.floor_max = floor_lo + floor_span;
    impl_->sim_grid = {sw, sh, grid.origin_x, grid.origin_y,
                       grid.span_units / static_cast<float>(sw)};
    impl_->cached_air_map = grid.air_map;
    impl_->current_fluid = 0;
    impl_->current_pressure = 0;
    impl_->steps = 0;
    impl_->fluid_valid = false;
    impl_->blend_valid = false;
    impl_->clock.reset();
    return true;
}

void WindFluidSolverDX11::reset_and_prewarm(ID3D11DeviceContext* ctx, double replay_time,
                                            const WindFluidParams& params,
                                            const DirectionalEmitter* emitters,
                                            uint32_t emitter_count, int prewarm_steps,
                                            float prewarm_seconds) {
    if (!ctx || !impl_->initialized || !impl_->sim_grid.valid())
        return;

    const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (auto& s : impl_->fluid)
        ctx->ClearUnorderedAccessViewFloat(s.uav.Get(), zero);
    for (auto& p : impl_->pressure)
        ctx->ClearUnorderedAccessViewFloat(p.uav.Get(), zero);
    ctx->ClearUnorderedAccessViewFloat(impl_->scalar.uav.Get(), zero);
    impl_->current_fluid = 0;
    impl_->current_pressure = 0;
    impl_->fluid_valid = true;
    impl_->blend_valid = false;
    impl_->tick = static_cast<int64_t>(std::floor(replay_time * kTickRate + 1e-9));
    impl_->reset_tick = impl_->tick;
    impl_->invalidate_checkpoints();

    const int n_steps = std::max(0, prewarm_steps);
    if (n_steps == 0 || prewarm_seconds <= 0.0f)
        return;

    const float dt = prewarm_seconds / static_cast<float>(n_steps);
    WindStepConstants cb{};
    for (int s = 0; s < n_steps; ++s) {
        const double t = replay_time - static_cast<double>(prewarm_seconds) +
                         static_cast<double>(s + 1) * static_cast<double>(dt);
        impl_->fill_constants(cb, dt, t, params, nullptr, 0, emitters, emitter_count);
        ctx->UpdateSubresource(impl_->constants.Get(), 0, nullptr, &cb, 0, 0);
        impl_->run_one_step(ctx, params.jacobi_iterations);
    }
}

void WindFluidSolverDX11::step_dt(ID3D11DeviceContext* ctx, float dt, double sim_time,
                                  const WindFluidParams& params, const FluidBody* bodies,
                                  uint32_t body_count, const DirectionalEmitter* emitters,
                                  uint32_t emitter_count) {
    if (!ctx || !impl_->initialized || !impl_->sim_grid.valid() || dt <= 0.0f)
        return;
    impl_->invalidate_checkpoints();
    if (!impl_->fluid_valid) {
        const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        for (auto& s : impl_->fluid)
            ctx->ClearUnorderedAccessViewFloat(s.uav.Get(), zero);
        for (auto& p : impl_->pressure)
            ctx->ClearUnorderedAccessViewFloat(p.uav.Get(), zero);
        impl_->fluid_valid = true;
    }

    WindStepConstants cb{};
    impl_->fill_constants(cb, dt, sim_time, params, bodies, body_count, emitters, emitter_count);
    ctx->UpdateSubresource(impl_->constants.Get(), 0, nullptr, &cb, 0, 0);
    impl_->run_one_step(ctx, params.jacobi_iterations);
}

int WindFluidSolverDX11::step_replay_time(ID3D11DeviceContext* ctx, double replay_time,
                                          const WindFluidParams& params, const FluidBody* bodies,
                                          uint32_t body_count, const DirectionalEmitter* emitters,
                                          uint32_t emitter_count, double anchor_time) {
    if (!ctx || !impl_->initialized || !impl_->sim_grid.valid() || !std::isfinite(replay_time))
        return 0;
    Impl& m = *impl_;
    const int64_t target = static_cast<int64_t>(std::floor(replay_time * kTickRate + 1e-9));
    const float frac = static_cast<float>(
        std::clamp(replay_time * kTickRate - static_cast<double>(target), 0.0, 1.0));
    const bool anchored = std::isfinite(anchor_time) && anchor_time >= 0.0;
    const int64_t anchor_tick =
        anchored ? static_cast<int64_t>(std::floor(anchor_time * kTickRate + 1e-9)) : -1;
    if (anchor_tick != m.anchor_tick) {
        m.anchor_tick = anchor_tick;
        m.re_anchored = false;
    }
    const uint64_t state_hash = hash_canonical_state(m.sim_grid, params, emitters, emitter_count);
    if (state_hash != m.checkpoint_hash) {
        m.invalidate_checkpoints();
        m.checkpoint_hash = state_hash;
    }
    const bool canonical = anchored && target >= anchor_tick;
    int64_t reset = (canonical ? anchor_tick : target) - kPrewarmTicks;
    const int64_t forward_limit = canonical ? kMaxCatchupTicks : 90;
    bool must_reset = !m.fluid_valid || target + 1 < m.tick ||
                      target + 1 - m.tick > forward_limit ||
                      (canonical && !m.re_anchored && m.reset_tick != reset);
    if (must_reset) {
        m.re_anchored = false;
        if (target + 1 - reset > kMaxCatchupTicks) {
            reset = target - kPrewarmTicks;
            m.re_anchored = canonical;
        }
    }

    int stepped = 0;
    if (must_reset) {
        const int best_cp = canonical ? m.find_best_checkpoint(target, reset, state_hash) : -1;
        if (best_cp >= 0) {
            const auto& cp = m.checkpoints[best_cp];
            ctx->CopyResource(m.fluid[0].texture.Get(), cp.fluid.Get());
            ctx->CopyResource(m.pressure[0].texture.Get(), cp.pressure.Get());
            m.current_fluid = 0;
            m.current_pressure = 0;
            m.fluid_valid = true;
            m.tick = cp.tick;
            m.reset_tick = reset;
            m.checkpoint_trajectory_clean = true;
        } else {
            const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            for (auto& f : m.fluid)
                ctx->ClearUnorderedAccessViewFloat(f.uav.Get(), zero);
            for (auto& pr : m.pressure)
                ctx->ClearUnorderedAccessViewFloat(pr.uav.Get(), zero);
            ctx->ClearUnorderedAccessViewFloat(m.scalar.uav.Get(), zero);
            m.current_fluid = 0;
            m.current_pressure = 0;
            m.fluid_valid = true;
            m.tick = reset;
            m.reset_tick = reset;
            m.checkpoint_trajectory_clean = true;
        }
    }
    const float dt = static_cast<float>(1.0 / kTickRate);
    WindStepConstants step_cb{};
    while (m.tick < target + 1) {
        if (canonical && m.checkpoint_trajectory_clean)
            m.maybe_record_checkpoint(ctx, anchor_tick, m.reset_tick, state_hash);
        if (m.tick == target)
            ctx->CopyResource(m.previous.texture.Get(), m.fluid[m.current_fluid].texture.Get());
        const double t = static_cast<double>(m.tick + 1) / kTickRate;
        m.fill_constants(step_cb, dt, t, params, nullptr, 0, emitters, emitter_count);
        ctx->UpdateSubresource(m.constants.Get(), 0, nullptr, &step_cb, 0, 0);
        m.run_one_step(ctx, params.jacobi_iterations);
        ++m.tick;
        ++stepped;
    }
    if (canonical && m.checkpoint_trajectory_clean)
        m.maybe_record_checkpoint(ctx, anchor_tick, m.reset_tick, state_hash);

    WindStepConstants cb{};
    m.fill_constants(cb, dt, replay_time, params, bodies, body_count, nullptr, 0);
    cb.map_scale_info[2] = frac;
    ctx->UpdateSubresource(m.constants.Get(), 0, nullptr, &cb, 0, 0);
    ID3D11Buffer* cbs[1] = {m.constants.Get()};
    ctx->CSSetConstantBuffers(0, 1, cbs);
    ID3D11ShaderResourceView* next[1] = {m.fluid[m.current_fluid].srv.Get()};
    ctx->CSSetShaderResources(4, 1, next);
    m.dispatch(ctx, kBlend, m.previous.srv.Get(), nullptr, nullptr, m.blended.uav.Get(), nullptr);
    ID3D11ShaderResourceView* none[1] = {};
    ctx->CSSetShaderResources(4, 1, none);
    m.blend_valid = true;
    return stepped;
}

bool WindFluidSolverDX11::readback_diagnostics(ID3D11DeviceContext* ctx, FluidDiagnostics& out_diag,
                                               std::vector<uint8_t>* out_topdown_rgba,
                                               const FluidBody* bodies, uint32_t body_count,
                                               const DirectionalEmitter* emitters,
                                               uint32_t emitter_count) const {
    if (!ctx || !impl_->initialized || !impl_->fluid_valid || !impl_->sim_grid.valid())
        return false;

    const uint32_t w = impl_->sim_grid.width;
    const uint32_t h = impl_->sim_grid.height;

    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = w;
    sd.Height = h;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(impl_->device->CreateTexture2D(&sd, nullptr, &staging)))
        return false;

    ctx->CopyResource(staging.Get(), impl_->blend_valid
                                         ? impl_->blended.texture.Get()
                                         : impl_->fluid[impl_->current_fluid].texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;

    std::vector<float> vx(static_cast<size_t>(w) * h);
    std::vector<float> vy(static_cast<size_t>(w) * h);
    std::vector<float> dens(static_cast<size_t>(w) * h);
    std::vector<uint8_t> solid(static_cast<size_t>(w) * h);

    out_diag = FluidDiagnostics{};
    out_diag.width = w;
    out_diag.height = h;
    double open_speed_sum = 0.0;
    double open_dens_sum = 0.0;
    uint32_t open_cells = 0;

    for (uint32_t y = 0; y < h; ++y) {
        const auto* row = reinterpret_cast<const uint16_t*>(
            static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch);
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = static_cast<size_t>(y) * w + x;
            const float u = half_to_float(row[x * 4 + 0]);
            const float v = half_to_float(row[x * 4 + 1]);
            const float d = half_to_float(row[x * 4 + 2]);
            const float s = half_to_float(row[x * 4 + 3]);

            if (!std::isfinite(u) || !std::isfinite(v) || !std::isfinite(d) || !std::isfinite(s)) {
                ++out_diag.non_finite_cells;
                continue;
            }
            vx[idx] = u;
            vy[idx] = v;
            dens[idx] = d;
            solid[idx] = (s > 0.5f) ? 1u : 0u;
            const float spd = std::sqrt(u * u + v * v);
            if (solid[idx]) {
                ++out_diag.solid_cells;
                out_diag.max_solid_speed = std::max(out_diag.max_solid_speed, spd);
            } else {
                ++open_cells;
                open_speed_sum += spd;
                open_dens_sum += d;
                out_diag.max_speed = std::max(out_diag.max_speed, spd);
                out_diag.max_density = std::max(out_diag.max_density, d);
            }
        }
    }
    ctx->Unmap(staging.Get(), 0);

    if (open_cells > 0) {
        out_diag.mean_open_speed = static_cast<float>(open_speed_sum / open_cells);
        out_diag.mean_open_density = static_cast<float>(open_dens_sum / open_cells);
    }

    double div_sq_sum = 0.0;
    uint32_t div_cnt = 0;
    const float inv_2h = 1.0f / (2.0f * impl_->sim_grid.cell_units);
    for (uint32_t y = 1; y + 1 < h; ++y) {
        for (uint32_t x = 1; x + 1 < w; ++x) {
            const size_t idx = static_cast<size_t>(y) * w + x;
            if (solid[idx])
                continue;
            const float dvx = vx[idx + 1] - vx[idx - 1];
            const float dvy = vy[idx + w] - vy[idx - w];
            const float div = (dvx + dvy) * inv_2h;
            div_sq_sum += static_cast<double>(div) * static_cast<double>(div);
            ++div_cnt;
        }
    }
    if (div_cnt > 0)
        out_diag.rms_open_divergence = static_cast<float>(std::sqrt(div_sq_sum / div_cnt));

    if (out_topdown_rgba) {
        out_topdown_rgba->assign(static_cast<size_t>(w) * h * 4, 255u);
        for (uint32_t y = 0; y < h; ++y) {
            const uint32_t img_y = h - 1 - y;
            for (uint32_t x = 0; x < w; ++x) {
                const size_t idx = static_cast<size_t>(y) * w + x;
                const size_t o = (static_cast<size_t>(img_y) * w + x) * 4;
                if (solid[idx]) {
                    (*out_topdown_rgba)[o + 0] = 44;
                    (*out_topdown_rgba)[o + 1] = 48;
                    (*out_topdown_rgba)[o + 2] = 62;
                } else {
                    const float s_vis = std::clamp(dens[idx] / 1.4f, 0.0f, 1.0f);
                    const float spd = std::sqrt(vx[idx] * vx[idx] + vy[idx] * vy[idx]);
                    const float v_vis = std::clamp(spd / 900.0f, 0.0f, 1.0f);
                    (*out_topdown_rgba)[o + 0] = static_cast<uint8_t>(
                        std::clamp(20.0f + s_vis * 218.0f + v_vis * 32.0f, 0.0f, 255.0f));
                    (*out_topdown_rgba)[o + 1] = static_cast<uint8_t>(
                        std::clamp(24.0f + s_vis * 172.0f + v_vis * 48.0f, 0.0f, 255.0f));
                    (*out_topdown_rgba)[o + 2] = static_cast<uint8_t>(
                        std::clamp(34.0f + s_vis * 88.0f + v_vis * 96.0f, 0.0f, 255.0f));
                }
                (*out_topdown_rgba)[o + 3] = 255u;
            }
        }

        const auto draw_dot = [&](float wx, float wy, int rad, uint8_t r, uint8_t g, uint8_t b) {
            const int gx = static_cast<int>(
                std::floor((wx - impl_->sim_grid.origin_x) / impl_->sim_grid.cell_units));
            const int gy = static_cast<int>(
                std::floor((wy - impl_->sim_grid.origin_y) / impl_->sim_grid.cell_units));
            const int py = static_cast<int>(h) - 1 - gy;
            for (int dy = -rad; dy <= rad; ++dy) {
                for (int dx = -rad; dx <= rad; ++dx) {
                    if (dx * dx + dy * dy > rad * rad)
                        continue;
                    const int px = gx + dx, qy = py + dy;
                    if (px < 0 || px >= static_cast<int>(w) || qy < 0 || qy >= static_cast<int>(h))
                        continue;
                    const size_t o = (static_cast<size_t>(qy) * w + static_cast<size_t>(px)) * 4;
                    (*out_topdown_rgba)[o + 0] = r;
                    (*out_topdown_rgba)[o + 1] = g;
                    (*out_topdown_rgba)[o + 2] = b;
                    (*out_topdown_rgba)[o + 3] = 255;
                }
            }
        };

        if (emitters) {
            for (uint32_t i = 0; i < std::min(emitter_count, kMaxFluidEmitters); ++i) {
                if (emitters[i].active_weight > 0.01f)
                    draw_dot(emitters[i].world_pos[0], emitters[i].world_pos[1], 4, 72, 232, 206);
            }
        }
        if (bodies) {
            for (uint32_t i = 0; i < std::min(body_count, kMaxFluidBodies); ++i) {
                if (bodies[i].active > 0.01f)
                    draw_dot(bodies[i].world_pos[0], bodies[i].world_pos[1], 3, 255, 108, 118);
            }
        }
    }
    return true;
}

bool WindFluidSolverDX11::ready() const noexcept {
    return impl_->initialized;
}
bool WindFluidSolverDX11::has_grid() const noexcept {
    return impl_->sim_grid.valid();
}
FluidGridInfo WindFluidSolverDX11::sim_grid_info() const noexcept {
    return impl_->sim_grid;
}
FluidGridInfo WindFluidSolverDX11::map_grid_info() const noexcept {
    return impl_->map_grid;
}
uint32_t WindFluidSolverDX11::total_steps() const noexcept {
    return impl_->steps;
}

ID3D11ShaderResourceView* WindFluidSolverDX11::fluid_srv() const noexcept {
    if (!impl_->fluid_valid)
        return nullptr;
    return impl_->blend_valid ? impl_->blended.srv.Get()
                              : impl_->fluid[impl_->current_fluid].srv.Get();
}
ID3D11ShaderResourceView* WindFluidSolverDX11::air_map_srv() const noexcept {
    return impl_->air_map_srv.Get();
}
ID3D11ShaderResourceView* WindFluidSolverDX11::tops_srv() const noexcept {
    return impl_->tops_srv.Get();
}
ID3D11ShaderResourceView* WindFluidSolverDX11::street_z_srv() const noexcept {
    return impl_->street_z_srv.Get();
}
ID3D11ShaderResourceView* WindFluidSolverDX11::floor_z_srv() const noexcept {
    return impl_->floor_z_srv.Get();
}
ID3D11ShaderResourceView* WindFluidSolverDX11::noise_3d_srv() const noexcept {
    return impl_->noise_3d_srv.Get();
}

}
