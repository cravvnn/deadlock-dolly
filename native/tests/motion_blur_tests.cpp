// Motion blur (B-18): the shared plan math (dolly_shutter.hpp, mirrored by
// dolly/shutter.py), the recorder's sub-frame schedule, the movie-audio span,
// the engine-rate estimate, and the real accumulation shaders on DX11 WARP
// (linear-light sRGB round trip, averaging, moving bars, gating, partial
// resolve, alpha, state restore, leaks) plus the deferred Post-FX grain.
#include "dolly_capture_estimate.hpp"
#include "dolly_post_fx_dx11.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_shutter.hpp"
#include "dolly_shutter_dx11.hpp"
#include "dolly_sound_capture.hpp"
#include "dolly_stage.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace sh = dolly::shutter;

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

// ------------------------------------------------------------ 1..4 plan math
void plan_tests() {
    // 1. All 12 (samples, angle) pairs: S, m and 360 x A / S == angle.
    struct Row {
        std::uint32_t a, angle, s;
    } rows[] = {{4, 90, 16},  {4, 180, 8},   {4, 360, 4},   {8, 90, 32},
                {8, 180, 16}, {8, 360, 8},   {16, 90, 64},  {16, 180, 32},
                {16, 360, 16}, {32, 90, 128}, {32, 180, 64}, {32, 360, 32}};
    for (const auto& r : rows) {
        const auto p = sh::plan(r.a, r.angle);
        expect(p.samples == r.a && p.sub_steps == r.s && p.sharp == r.a / 2 && p.active(),
               "plan table: samples, sub_steps, sharp");
        expect(360 * p.samples / p.sub_steps == r.angle, "plan: effective angle is exact");
    }
    for (std::uint32_t angle : {90u, 180u, 360u, 270u, 0u}) {
        const auto p = sh::plan(1, angle);
        expect(p.samples == 1 && p.sub_steps == 1 && p.sharp == 0 && !p.active(),
               "plan(1, any) is {1, 1, 0}");
    }
    for (std::uint32_t bad : {0u, 2u, 3u, 5u, 64u}) {
        expect(!sh::valid_samples(bad) && !sh::plan(bad, 180).active(), "invalid samples rejected");
    }
    expect(!sh::valid_angle(270) && !sh::valid_angle(45) && !sh::plan(8, 270).active(),
           "270 degrees is not a preset");

    // 2. limit_samples: the reach table at 1x with the 3840 cap.
    struct Reach {
        std::uint32_t fps, r360, r180, r90;
    } reach[] = {{30, 32, 32, 32}, {60, 32, 32, 16}, {120, 32, 16, 8}, {300, 8, 4, 1},
                 {600, 4, 1, 1}};
    for (const auto& r : reach) {
        expect(sh::limit_samples(r.fps, 1.0, 32, 360) == r.r360, "limit_samples 360 at 1x");
        expect(sh::limit_samples(r.fps, 1.0, 32, 180) == r.r180, "limit_samples 180 at 1x");
        expect(sh::limit_samples(r.fps, 1.0, 32, 90) == r.r90, "limit_samples 90 at 1x");
    }
    expect(sh::limit_samples(60, 0.25, 32, 180) == 8, "60 fps, 0.25x, 180 -> 8x");
    expect(sh::limit_samples(60, 0.5, 32, 180) == 16, "60 fps, 0.5x, 180 -> 16x");
    expect(sh::limit_samples(120, 2.0, 32, 90) == 16, "120 fps, 2x, 90 -> 16x");
    expect(sh::limit_samples(120, 4.0, 32, 90) == 16, "120 fps, 4x, 90 -> 16x (10000 movie fps cap)");
    expect(sh::limit_samples(600, 0.25, 32, 360) == 1, "nothing fits -> 1");
    expect(sh::limit_samples(60, 1.0, 8, 180) == 8, "never raises the request");
    expect(sh::limit_samples(60, 1.0, 1, 180) == 1, "off stays off");
    expect(sh::engine_fps(60, 1.0, 16) == 960.0 && sh::engine_fps(60, 0.5, 16) == 1920.0,
           "engine_fps = fps x S / speed");

    // 3. Wire codes round-trip.
    for (std::uint32_t a : sh::kSamples)
        expect(sh::samples_from_code(sh::samples_code(a)) == a, "samples code round trip");
    for (std::uint32_t d : sh::kAngles)
        expect(sh::angle_from_code(sh::angle_code(d)) == d, "angle code round trip");
    expect(sh::samples_code(1) == 0 && sh::samples_code(4) == 1 && sh::samples_code(8) == 2 &&
               sh::samples_code(16) == 3 && sh::samples_code(32) == 4,
           "samples codes 0..4");
    expect(sh::angle_code(180) == 0 && sh::angle_code(90) == 1 && sh::angle_code(360) == 2,
           "angle codes 180 -> 0, 90 -> 1, 360 -> 2");
    expect(sh::samples_from_code(5) == 0 && sh::samples_from_code(7) == 0 &&
               sh::angle_from_code(3) == 0,
           "codes above the presets decode to nothing");

    // 4. accumulates.
    using dolly::video::Plate;
    expect(sh::accumulates(Plate::Unspecified) && sh::accumulates(Plate::Color) &&
               sh::accumulates(Plate::World) && sh::accumulates(Plate::EffectsBlack) &&
               sh::accumulates(Plate::EffectsWhite),
           "colour, world, and effects matte plates accumulate");
    expect(!sh::accumulates(Plate::Players) && !sh::accumulates(Plate::Depth),
           "players (offline blend) and depth plates stay sharp");

    // 4b. Stage fixed-step sub-step rate sync (Track S: Players pass & map movers).
    expect(dolly::stage::step_fps(0, 60, 16) == 960u,
           "stage Players pass uses editor_fps * shutter_sub_steps to match host_framerate");
    expect(dolly::stage::step_fps(0, 120, 8) == 960u,
           "stage Players pass scales with editor_fps and sub_steps");
    expect(dolly::stage::step_fps(0, 60, 1) == 60u,
           "stage Players pass keeps editor_fps when shutter is off");
    expect(dolly::stage::step_fps(960, 60, 16) == 960u,
           "stage Color pass prefers live recorder sub-step rate when recorder_fps is active");
}

// ------------------------------------------------------- 5..7 sub-frame grid
void schedule_tests() {
    // 5. Per S steps: exactly A blends, one sharp at m, one resolve at A-1, one close at S-1.
    for (std::uint32_t a : {4u, 8u, 16u, 32u})
        for (std::uint32_t angle : sh::kAngles) {
            const auto p = sh::plan(a, angle);
            std::uint32_t blends = 0, sharps = 0, resolves = 0, closes = 0, opens = 0;
            for (std::uint32_t i = 0; i < p.sub_steps; ++i) {
                const auto st = sh::schedule(p, i);
                blends += st.blend;
                opens += st.open;
                if (st.sharp) {
                    ++sharps;
                    expect(i == p.sharp && i < a, "sharp at m inside the open shutter");
                }
                if (st.resolve) {
                    ++resolves;
                    expect(i == a - 1 && i >= p.sharp, "resolve at A-1, after the sharp step");
                }
                if (st.close) {
                    ++closes;
                    expect(i == p.sub_steps - 1, "close at S-1");
                }
                expect(st.blend == (i < a), "blend only inside the open shutter");
            }
            expect(blends == a && sharps == 1 && resolves == 1 && closes == 1 && opens == 1,
                   "schedule counts per output frame");
        }

    // 6. Midpoint selection: 3 output frames of synthetic phases and cameras;
    // frame k stamps step k x S + m, its depth index is k.
    for (std::uint32_t angle : sh::kAngles) {
        const auto p = sh::plan(8, angle);
        struct Stamp {
            double phase = -1, camera = -1;
            std::uint64_t depth_index = 0;
        };
        std::vector<Stamp> frames;
        Stamp open;
        std::uint64_t submitted = 0;
        std::uint32_t index = 0;
        for (std::uint32_t step = 0; step < 3 * p.sub_steps; ++step) {
            const double phase = 0.125 + step * 0.001, camera = phase * 10.0;
            const auto st = sh::schedule(p, index);
            if (st.open)
                open = {};
            if (st.sharp)
                open = {phase, camera, submitted};
            if (st.close) {
                frames.push_back(open);
                ++submitted;
                index = 0;
            } else {
                ++index;
            }
        }
        bool ok = frames.size() == 3;
        for (std::size_t k = 0; ok && k < frames.size(); ++k) {
            const double want = 0.125 + double(k * p.sub_steps + p.sharp) * 0.001;
            ok = std::fabs(frames[k].phase - want) < 1e-12 &&
                 std::fabs(frames[k].camera - want * 10.0) < 1e-12 && frames[k].depth_index == k;
        }
        expect(ok, "phase, camera and depth index come from step k x S + m");
    }

    // 7. End-of-shot flush: completion before m drops the open frame; after m it
    // is kept with count = the sub-frames added so far.
    const auto p = sh::plan(8, 180); // S 16, m 4
    for (std::uint32_t done = 1; done < p.sub_steps; ++done) {
        bool sharp_taken = false;
        std::uint32_t added = 0;
        for (std::uint32_t i = 0; i < done; ++i) {
            const auto st = sh::schedule(p, i);
            added += st.blend;
            sharp_taken = sharp_taken || st.sharp;
        }
        const bool kept = sh::keep_open_frame(done, sharp_taken);
        expect(kept == (done > p.sharp), "flush keeps the frame only after its sharp sub-frame");
        if (kept)
            expect(added == std::min(done, p.samples) && added > 0, "flush resolves `added` samples");
    }
    expect(!sh::keep_open_frame(0, true), "no open frame, nothing to flush");
}

// --------------------------------------------------- 8, 9 audio and estimate
void audio_and_estimate_tests() {
    dolly::MovieAudioSample a{}, b{};
    // 8. count == 1 equals movie_audio_frame.
    for (std::uint64_t frame : {0ull, 1ull, 175ull, 9999ull}) {
        expect(dolly::movie_audio_span(7, frame, 1, 60, a) && dolly::movie_audio_frame(7, frame, 60, b) &&
                   a.first == b.first && a.end == b.end && a.movie_frame == b.movie_frame &&
                   a.rate == 44100 && a.frames == 1 && a.movie_fps == 60,
               "span of one frame equals movie_audio_frame");
    }
    // Consecutive spans are contiguous; 60 fps x 16 over 1,000 frames covers exactly
    // 1000 x 44100 / 60 samples.
    std::uint64_t total = 0, previous_end = 0;
    bool contiguous = true;
    for (std::uint64_t k = 0; k < 1000; ++k) {
        if (!dolly::movie_audio_span(7, k * 16, 16, 960, a)) {
            contiguous = false;
            break;
        }
        contiguous = contiguous && (k == 0 || a.first == previous_end) && a.frames == 16 &&
                     a.movie_fps == 960;
        previous_end = a.end;
        total += a.end - a.first;
    }
    expect(contiguous, "consecutive spans are contiguous");
    expect(total == 1000ull * 44100 / 60, "1,000 output frames cover 1000 x 44100 / 60 samples");
    expect(!dolly::movie_audio_span(0, 0, 16, 960, a) && !dolly::movie_audio_span(7, 0, 0, 960, a) &&
               !dolly::movie_audio_span(7, 0, 16, 0, a) &&
               !dolly::movie_audio_span(7, 0, 16, 10001, a) &&
               !dolly::movie_audio_span(7, UINT64_MAX, 16, 960, a),
           "span rejects no take, no count, no rate and overflow");

    // 9. The learned rate is in engine frames per second.
    using namespace dolly::estimate;
    expect(scaled_rate(120, 16) == 7.5 && scaled_rate(120, 1) == 120 && scaled_rate(0, 4) == 0,
           "scaled_rate divides by sub_steps");
    expect(estimate_line(1572, 26.2, scaled_rate(120, 16)) ==
               "1,572 frames \xC2\xB7 26.2 s of video \xC2\xB7 about 3 min to record",
           "the worked estimate example");

    // Stage clock: step_fps = fps x S moves exactly speed / fps per S steps.
    for (std::uint32_t s : {1u, 8u, 16u, 64u}) {
        dolly::stage::Clock clock;
        clock.start(2.0, 0.0);
        double phase = clock.advance(2.0, 0.0, 0.5, 60 * s);
        for (std::uint32_t step = 0; step < 10 * s; ++step)
            phase = clock.advance(phase, 0.0, 0.5, 60 * s);
        expect(std::fabs(phase - (2.0 + 10 * 0.5 / 60.0)) < 1e-9,
               "stage clock at fps x S advances speed / fps per output frame");
    }
    // B-10 speed curve x B-18: every output frame consumes exactly S admitted
    // views and the phase follows the curve at the output clock; the per-view
    // host_framerate is (fps x S) / speed(t).
    {
        const dolly::speed_curve::Key keys[] = {{0.0, 1.0, 0}, {1.0, 0.25, 0}, {2.0, 1.0, 0}};
        dolly::speed_curve::Map map;
        expect(map.compile(keys, 3, 2.0), "speed curve compiles");
        const std::uint32_t fps = 60, s = 16, step_fps = fps * s;
        dolly::stage::Clock clock;
        clock.start(0.0, 0.0);
        double phase = clock.advance_mapped(0.0, 0.0, map, step_fps);
        bool locked = true, rate_ok = true;
        for (std::uint32_t frame = 1; frame <= 60 && locked; ++frame) {
            for (std::uint32_t view = 0; view < s; ++view) {
                const double next = map.advance(phase, 1.0 / step_fps);
                const double host = 1.0 / (next - phase);
                const double want = double(step_fps) / map.speed_at(phase);
                rate_ok = rate_ok && std::fabs(host - want) / want < 0.02;
                phase = clock.advance_mapped(phase, 0.0, map, step_fps);
            }
            locked = std::fabs(phase - map.shot_time(double(frame) / fps)) < 1e-9;
        }
        expect(locked, "S views per output frame follow the curve's output clock");
        expect(rate_ok, "curved host_framerate composes to fps x S / speed(t)");
        expect(sh::engine_fps(fps, map.min_speed(), s) > sh::engine_fps(fps, 1.0, s),
               "the cap is checked at the curve's minimum speed");
    }
}

// ------------------------------------------------------------- GPU (WARP)
struct Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
};

bool make_gpu(Gpu& gpu) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1,
                                       D3D11_SDK_VERSION, &gpu.device, nullptr, &gpu.context));
}

constexpr UINT kW = 64, kH = 64;
using Image = std::vector<std::uint32_t>; // 4 bytes per pixel in memory order

ComPtr<ID3D11Texture2D> make_buffer(Gpu& gpu, const Image& pixels, DXGI_FORMAT format) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kW;
    desc.Height = kH;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA init{pixels.data(), kW * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    gpu.device->CreateTexture2D(&desc, &init, &texture);
    return texture;
}

void upload(Gpu& gpu, ID3D11Texture2D* texture, const Image& pixels) {
    gpu.context->UpdateSubresource(texture, 0, nullptr, pixels.data(), kW * 4, 0);
}

Image download(Gpu& gpu, ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    desc.SampleDesc = {1, 0};
    ComPtr<ID3D11Texture2D> staging;
    Image out;
    if (FAILED(gpu.device->CreateTexture2D(&desc, nullptr, &staging)))
        return out;
    gpu.context->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return out;
    out.resize(std::size_t(desc.Width) * desc.Height);
    for (UINT y = 0; y < desc.Height; ++y)
        std::memcpy(&out[std::size_t(y) * desc.Width],
                    static_cast<const std::uint8_t*>(mapped.pData) + std::size_t(y) * mapped.RowPitch,
                    desc.Width * 4u);
    gpu.context->Unmap(staging.Get(), 0);
    return out;
}

std::uint32_t grey(std::uint32_t code, std::uint32_t alpha = 255) {
    return code | (code << 8) | (code << 16) | (alpha << 24);
}
int byte(std::uint32_t p, int c) {
    return int((p >> (8 * c)) & 0xffu);
}
int expected_code(double linear) {
    const double c = linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
    return int(std::floor(std::clamp(c, 0.0, 1.0) * 255.0 + 0.5));
}

Image ramp() {
    Image px(std::size_t(kW) * kH);
    for (UINT i = 0; i < kW * kH; ++i)
        px[i] = grey(i % 256u);
    return px;
}
Image flat(std::uint32_t code, std::uint32_t alpha = 255) {
    return Image(std::size_t(kW) * kH, grey(code, alpha));
}
Image bar(UINT column) {
    Image px = flat(0);
    for (UINT y = 0; y < kH; ++y)
        px[std::size_t(y) * kW + column] = grey(255);
    return px;
}

int max_error(const Image& a, const Image& b, bool alpha = true) {
    if (a.size() != b.size() || a.empty())
        return 999;
    int worst = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        for (int c = 0; c < (alpha ? 4 : 3); ++c)
            worst = (std::max)(worst, std::abs(byte(a[i], c) - byte(b[i], c)));
    return worst;
}

D3D11_TEXTURE2D_DESC desc_of(ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    return desc;
}

const DXGI_FORMAT kFormats[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                                DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB};

// 10, 14: static scenes resolve to their input.
void round_trip_tests(Gpu& gpu) {
    const Image input = ramp();
    for (const auto format : kFormats) {
        auto buffer = make_buffer(gpu, input, format);
        for (std::uint32_t a : {4u, 8u, 16u, 32u}) {
            shutter_dx11::Accumulator acc;
            const bool ready = acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), a);
            expect(ready && acc.float32(), "prepare (float32 sum)");
            if (!ready)
                continue;
            for (std::uint32_t i = 0; i < a; ++i)
                expect(acc.add(gpu.context.Get(), buffer.Get(), i == 0), "add");
            expect(acc.resolve(gpu.context.Get(), a), "resolve");
            expect(max_error(download(gpu, acc.resolved()), input) == 0,
                   "10. a static 256-code ramp resolves to its exact bytes (float32)");
            // 14. Partial resolve: A/2 + 1 samples of a static frame.
            for (std::uint32_t i = 0; i < a / 2 + 1; ++i)
                acc.add(gpu.context.Get(), buffer.Get(), i == 0);
            expect(acc.resolve(gpu.context.Get(), a / 2 + 1) &&
                       max_error(download(gpu, acc.resolved()), input) == 0,
                   "14. a partial resolve keeps the brightness (gain samples / count)");

            shutter_dx11::Accumulator half;
            expect(half.prepare(gpu.device.Get(), desc_of(buffer.Get()), a, false) && !half.float32(),
                   "the half-float fallback can be forced");
            for (std::uint32_t i = 0; i < a; ++i)
                half.add(gpu.context.Get(), buffer.Get(), i == 0);
            half.resolve(gpu.context.Get(), a);
            expect(max_error(download(gpu, half.resolved()), input) <= 1,
                   "10. the half-float fallback round-trips within one code");
        }
    }
    // One 4x MSAA back buffer: resolved before it is added.
    D3D11_TEXTURE2D_DESC msaa{};
    msaa.Width = kW;
    msaa.Height = kH;
    msaa.MipLevels = 1;
    msaa.ArraySize = 1;
    msaa.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    msaa.SampleDesc = {4, 0};
    msaa.Usage = D3D11_USAGE_DEFAULT;
    msaa.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> buffer;
    ComPtr<ID3D11RenderTargetView> target;
    if (SUCCEEDED(gpu.device->CreateTexture2D(&msaa, nullptr, &buffer)) &&
        SUCCEEDED(gpu.device->CreateRenderTargetView(buffer.Get(), nullptr, &target))) {
        const float colour[4] = {100.0f / 255.0f, 100.0f / 255.0f, 100.0f / 255.0f, 1.0f};
        gpu.context->ClearRenderTargetView(target.Get(), colour);
        shutter_dx11::Accumulator acc;
        expect(acc.prepare(gpu.device.Get(), msaa, 4), "prepare for a 4x MSAA back buffer");
        for (std::uint32_t i = 0; i < 4; ++i)
            acc.add(gpu.context.Get(), buffer.Get(), i == 0);
        acc.resolve(gpu.context.Get(), 4);
        expect(max_error(download(gpu, acc.resolved()), flat(100)) == 0,
               "10. an MSAA back buffer is resolved, then accumulated exactly");
    } else {
        expect(false, "WARP 4x MSAA target");
    }
}

// 11, 12, 13, 15: linear averaging, moving bars, gating, alpha.
void blend_tests(Gpu& gpu) {
    for (const auto format : kFormats) {
        auto buffer = make_buffer(gpu, flat(0), format);
        // 11. Half black, half white -> linear 0.5 -> code 188, not 128.
        {
            shutter_dx11::Accumulator acc;
            acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), 8);
            for (std::uint32_t i = 0; i < 8; ++i) {
                upload(gpu, buffer.Get(), flat(i < 4 ? 0 : 255));
                acc.add(gpu.context.Get(), buffer.Get(), i == 0);
            }
            acc.resolve(gpu.context.Get(), 8);
            const auto out = download(gpu, acc.resolved());
            expect(!out.empty() && std::abs(byte(out[0], 0) - 188) <= 1 &&
                       std::abs(byte(out[123], 2) - 188) <= 1,
                   "11. black and white average in linear light (188), not 128");
        }
        // 12. A 1-px white bar moving 1 px per sub-frame: A pixels at to_display(1 / A).
        for (std::uint32_t a : {4u, 8u, 16u, 32u}) {
            shutter_dx11::Accumulator acc;
            acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), a);
            for (std::uint32_t i = 0; i < a; ++i) {
                upload(gpu, buffer.Get(), bar(8 + i));
                acc.add(gpu.context.Get(), buffer.Get(), i == 0);
            }
            acc.resolve(gpu.context.Get(), a);
            const auto out = download(gpu, acc.resolved());
            const int want = expected_code(1.0 / a);
            bool ok = out.size() == std::size_t(kW) * kH;
            for (UINT y = 0; ok && y < kH; y += 7)
                for (UINT x = 0; ok && x < kW; ++x) {
                    const int v = byte(out[std::size_t(y) * kW + x], 1);
                    ok = (x >= 8 && x < 8 + a) ? std::abs(v - want) <= 1 : v == 0;
                }
            expect(ok, "12. a moving bar streaks A pixels at to_display(1 / A)");
        }
        // 13. Gating: the bar moves over all S steps, only the schedule's blends count.
        for (std::uint32_t angle : sh::kAngles) {
            const auto p = sh::plan(4, angle);
            shutter_dx11::Accumulator acc;
            acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), p.samples);
            std::uint32_t added = 0;
            Image out;
            for (std::uint32_t i = 0; i < p.sub_steps; ++i) {
                upload(gpu, buffer.Get(), bar(4 + i));
                const auto st = sh::schedule(p, i);
                if (st.blend)
                    acc.add(gpu.context.Get(), buffer.Get(), added++ == 0);
                if (st.resolve) {
                    acc.resolve(gpu.context.Get(), added);
                    out = download(gpu, acc.resolved());
                }
            }
            int lit = 0;
            for (UINT x = 0; x < kW && !out.empty(); ++x)
                lit += byte(out[x], 1) > 0;
            expect(lit == int(p.samples), "13. the streak is A pixels long, not S");
        }
        // 15. Alpha is averaged straight and preserved.
        {
            shutter_dx11::Accumulator acc;
            acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), 4);
            for (std::uint32_t i = 0; i < 4; ++i) {
                upload(gpu, buffer.Get(), flat(90, 77));
                acc.add(gpu.context.Get(), buffer.Get(), i == 0);
            }
            acc.resolve(gpu.context.Get(), 4);
            auto out = download(gpu, acc.resolved());
            expect(!out.empty() && byte(out[5], 3) == 77 && byte(out[5], 0) == 90,
                   "15. a static alpha is preserved exactly");
            for (std::uint32_t i = 0; i < 4; ++i) {
                upload(gpu, buffer.Get(), flat(90, i < 2 ? 0 : 255));
                acc.add(gpu.context.Get(), buffer.Get(), i == 0);
            }
            acc.resolve(gpu.context.Get(), 4);
            out = download(gpu, acc.resolved());
            expect(!out.empty() && std::abs(byte(out[9], 3) - 128) <= 1,
                   "15. alpha averages straight (0 and 255 -> 128)");
        }
    }
}

// 16. Every touched piece of context state is identical before and after.
void state_tests(Gpu& gpu) {
    auto buffer = make_buffer(gpu, ramp(), DXGI_FORMAT_R8G8B8A8_UNORM);
    auto& c = gpu.context;
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = 0x7;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_BACK;
    rd.ScissorEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> depth;
    gpu.device->CreateBlendState(&bd, &blend);
    gpu.device->CreateRasterizerState(&rd, &raster);
    gpu.device->CreateDepthStencilState(&dd, &depth);
    D3D11_TEXTURE2D_DESC td = desc_of(buffer.Get());
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> other_rt, other_srv_tex;
    gpu.device->CreateTexture2D(&td, nullptr, &other_rt);
    gpu.device->CreateTexture2D(&td, nullptr, &other_srv_tex);
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    gpu.device->CreateRenderTargetView(other_rt.Get(), nullptr, &rtv);
    gpu.device->CreateShaderResourceView(other_srv_tex.Get(), nullptr, &srv);
    const float factor[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    c->OMSetBlendState(blend.Get(), factor, 0x0f0f0f0f);
    c->RSSetState(raster.Get());
    c->OMSetDepthStencilState(depth.Get(), 3);
    ID3D11RenderTargetView* targets[] = {rtv.Get()};
    c->OMSetRenderTargets(1, targets, nullptr);
    ID3D11ShaderResourceView* views[] = {srv.Get()};
    c->PSSetShaderResources(0, 1, views);
    const D3D11_VIEWPORT vp{3.0f, 5.0f, 40.0f, 30.0f, 0.1f, 0.9f};
    c->RSSetViewports(1, &vp);
    const D3D11_RECT sc{1, 2, 33, 44};
    c->RSSetScissorRects(1, &sc);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);

    shutter_dx11::Accumulator acc;
    acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), 4);
    acc.add(c.Get(), buffer.Get(), true);
    acc.resolve(c.Get(), 1);

    ComPtr<ID3D11BlendState> blend_after;
    float factor_after[4]{};
    UINT mask_after = 0;
    c->OMGetBlendState(&blend_after, factor_after, &mask_after);
    ComPtr<ID3D11RasterizerState> raster_after;
    c->RSGetState(&raster_after);
    ComPtr<ID3D11DepthStencilState> depth_after;
    UINT ref_after = 0;
    c->OMGetDepthStencilState(&depth_after, &ref_after);
    ComPtr<ID3D11RenderTargetView> rtv_after;
    c->OMGetRenderTargets(1, &rtv_after, nullptr);
    ComPtr<ID3D11ShaderResourceView> srv_after;
    c->PSGetShaderResources(0, 1, &srv_after);
    UINT vp_count = 1, sc_count = 1;
    D3D11_VIEWPORT vp_after{};
    D3D11_RECT sc_after{};
    c->RSGetViewports(&vp_count, &vp_after);
    c->RSGetScissorRects(&sc_count, &sc_after);
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    c->IAGetPrimitiveTopology(&topology);
    expect(blend_after.Get() == blend.Get() && std::memcmp(factor_after, factor, sizeof(factor)) == 0 &&
               mask_after == 0x0f0f0f0fu,
           "16. blend state restored");
    expect(raster_after.Get() == raster.Get(), "16. rasterizer state restored");
    expect(depth_after.Get() == depth.Get() && ref_after == 3, "16. depth state restored");
    expect(rtv_after.Get() == rtv.Get(), "16. render target restored");
    expect(srv_after.Get() == srv.Get(), "16. SRV slot 0 restored");
    expect(vp_count == 1 && std::memcmp(&vp_after, &vp, sizeof(vp)) == 0, "16. viewport restored");
    expect(sc_count == 1 && std::memcmp(&sc_after, &sc, sizeof(sc)) == 0, "16. scissor restored");
    expect(topology == D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP, "16. topology restored");
    c->ClearState();
}

ULONG device_refs(ID3D11Device* device) {
    device->AddRef();
    return device->Release();
}

// 17. Nothing leaks: the device count after release() equals the count before prepare.
void leak_tests(Gpu& gpu) {
    auto buffer = make_buffer(gpu, ramp(), DXGI_FORMAT_B8G8R8A8_UNORM);
    gpu.context->ClearState();
    gpu.context->Flush();
    const ULONG before = device_refs(gpu.device.Get());
    {
        shutter_dx11::Accumulator acc;
        acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), 8);
        expect(acc.vram_bytes() == std::size_t(kW) * kH * 24, "float32 VRAM = 6 x frame bytes");
        acc.release();
        expect(acc.vram_bytes() == 0 && !acc.prepared(), "release drops every texture");
        expect(device_refs(gpu.device.Get()) == before, "17. prepare -> release leaks nothing");

        acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), 8);
        auto bigger = desc_of(buffer.Get());
        bigger.Width = 128;
        bigger.Height = 96;
        acc.prepare(gpu.device.Get(), bigger, 16);
        expect(acc.vram_bytes() == std::size_t(128) * 96 * 24, "resize re-prepares at the new size");
        acc.release();
        expect(device_refs(gpu.device.Get()) == before, "17. resize -> release leaks nothing");

        acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), 8);
        acc.add(gpu.context.Get(), buffer.Get(), true);
        acc.add(gpu.context.Get(), buffer.Get(), false);
        acc.release(); // stop mid-frame: add without resolve
        gpu.context->Flush();
        expect(device_refs(gpu.device.Get()) == before && acc.vram_bytes() == 0,
               "17. stop mid-frame leaks nothing");
        shutter_dx11::Accumulator half;
        half.prepare(gpu.device.Get(), desc_of(buffer.Get()), 4, false);
        expect(half.vram_bytes() == std::size_t(kW) * kH * 16, "half-float VRAM = 4 x frame bytes");
    }
    expect(device_refs(gpu.device.Get()) == before, "17. destruction leaks nothing");
    shutter_dx11::Accumulator bad;
    D3D11_TEXTURE2D_DESC hdr = desc_of(buffer.Get());
    hdr.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    expect(!bad.prepare(gpu.device.Get(), hdr, 8) && *bad.last_error() && !bad.prepared(),
           "an HDR back buffer is refused");
    expect(!bad.prepare(gpu.device.Get(), desc_of(buffer.Get()), 3), "samples must be a power of two");
    expect(device_refs(gpu.device.Get()) == before, "a refused prepare holds nothing");
}

// Deferred film grain: grain drawn once on the resolved frame equals grain on a
// single sharp frame, while grain averaged over sub-frames loses strength.
double deviation(const Image& img) {
    double sum = 0, sq = 0;
    for (auto p : img) {
        const double v = byte(p, 1);
        sum += v;
        sq += v * v;
    }
    const double n = double(img.size());
    return std::sqrt((std::max)(0.0, sq / n - (sum / n) * (sum / n)));
}

void grain_tests(Gpu& gpu) {
    const Image plate = flat(128);
    auto buffer = make_buffer(gpu, plate, DXGI_FORMAT_R8G8B8A8_UNORM);
    post_fx::Settings grain;
    grain.flags = post_fx::kFlagGrain;
    grain.values[post_fx::kGrainAmount] = 1.0f;
    grain.values[post_fx::kGrainSize] = 0.5f;
    post_fx::FrameInputs frame;
    frame.allow_warp = false;
    frame.grain_frame = 7;

    // One sharp frame with grain.
    post_fx::Renderer single;
    upload(gpu, buffer.Get(), plate);
    expect(single.render(gpu.device.Get(), gpu.context.Get(), buffer.Get(), grain, frame, nullptr),
           "grain draws on a back buffer");
    const Image sharp = download(gpu, buffer.Get());
    const double sigma = deviation(sharp);
    expect(sigma > 1.0, "grain is visible on a single frame");

    // Deferred: 8 clean sub-frames, resolved, grain drawn once on the resolved texture.
    shutter_dx11::Accumulator acc;
    acc.prepare(gpu.device.Get(), desc_of(buffer.Get()), 8);
    upload(gpu, buffer.Get(), plate);
    for (std::uint32_t i = 0; i < 8; ++i)
        acc.add(gpu.context.Get(), buffer.Get(), i == 0);
    acc.resolve(gpu.context.Get(), 8);
    post_fx::Renderer resolved_renderer;
    expect(resolved_renderer.render(gpu.device.Get(), gpu.context.Get(), acc.resolved(), grain, frame,
                                    nullptr),
           "grain draws on the typeless resolved texture");
    const Image deferred = download(gpu, acc.resolved());
    expect(max_error(deferred, sharp) == 0,
           "deferred grain on the resolved frame equals grain on a sharp frame");

    // Per sub-frame (what deferral avoids): grain averaged over 8 seeds weakens.
    for (std::uint32_t i = 0; i < 8; ++i) {
        upload(gpu, buffer.Get(), plate);
        frame.grain_frame = 100 + i;
        single.render(gpu.device.Get(), gpu.context.Get(), buffer.Get(), grain, frame, nullptr);
        acc.add(gpu.context.Get(), buffer.Get(), i == 0);
    }
    acc.resolve(gpu.context.Get(), 8);
    const double averaged = deviation(download(gpu, acc.resolved()));
    expect(averaged < sigma * 0.6, "grain averaged over sub-frames loses about 1/sqrt(A)");
    std::printf("grain deviation: sharp %.2f, deferred %.2f, averaged over 8 %.2f\n", sigma,
                deviation(deferred), averaged);
}

// 18. Bypass: S == 1 never enters the sub-frame path.
void bypass_tests() {
    using dolly::video::Plate;
    const auto off = sh::plan(1, 180);
    expect(!off.active(), "18. plan(1, 180) is inactive");
    for (Plate plate : {Plate::Unspecified, Plate::Color, Plate::World, Plate::Players,
                        Plate::EffectsBlack, Plate::EffectsWhite, Plate::Depth}) {
        expect(!sh::needs_accumulator(off, plate), "18. no accumulator is prepared when off");
        expect(sh::needs_accumulator(sh::plan(8, 180), plate) == sh::accumulates(plate),
               "the accumulator follows the plate when on");
    }
    const auto st = sh::schedule(off, 0);
    expect(!st.open && !st.blend && !st.sharp && !st.resolve && !st.close,
           "18. the schedule hands an inactive plan back to the single-frame path");
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    plan_tests();
    schedule_tests();
    audio_and_estimate_tests();
    bypass_tests();
    Gpu gpu;
    if (!make_gpu(gpu)) {
        std::printf("FAIL: no WARP device\n");
        return 1;
    }
    round_trip_tests(gpu);
    blend_tests(gpu);
    state_tests(gpu);
    grain_tests(gpu);
    leak_tests(gpu);
    if (failures) {
        std::printf("%d motion-blur check(s) failed.\n", failures);
        return 1;
    }
    std::printf("Motion blur: plan math, wire codes, sub-frame schedule, audio span, estimate, "
                "WARP accumulation, deferred grain, state, leaks and bypass passed.\n");
    return 0;
}
