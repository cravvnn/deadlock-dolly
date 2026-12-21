#include "dolly_depth_readback.hpp"
#include <d3d11.h>
#include <chrono>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
template <class T> struct Com {
    T* p = nullptr;
    ~Com() {
        if (p)
            p->Release();
    }
};
void check(D3D_DRIVER_TYPE driver, DXGI_FORMAT format, DXGI_FORMAT view_format) {
    using namespace dolly::depth;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, driver, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                        &device.p, &level, &context.p)),
            "Create DX11 device failed");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 17; // Forces row padding on typical drivers.
    desc.Height = 3;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    Com<ID3D11Texture2D> source;
    require(SUCCEEDED(device.p->CreateTexture2D(&desc, nullptr, &source.p)), "Create depth failed");
    D3D11_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = view_format;
    view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    Com<ID3D11DepthStencilView> depth;
    require(SUCCEEDED(device.p->CreateDepthStencilView(source.p, &view, &depth.p)),
            "Create DSV failed");
    Frame frame{17, 3, 0, 10.0, {{0, -1, 1.0 / 7, 0}, 0, 1}};
    // A suballocated per-view buffer and an unrelated buffer. No fixed slot
    // or CPU-provided projection can identify/linearize this sequence.
    frame.projection = {};
    D3D11_BUFFER_DESC buffer_desc{};
    buffer_desc.ByteWidth = 1024;
    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    Com<ID3D11Buffer> calibration, unrelated;
    require(SUCCEEDED(device.p->CreateBuffer(&buffer_desc, nullptr, &calibration.p)),
            "Create calibration buffer failed");
    const std::array<unsigned char, 1024> zeroes{};
    D3D11_SUBRESOURCE_DATA initial{};
    initial.pSysMem = zeroes.data();
    require(SUCCEEDED(device.p->CreateBuffer(&buffer_desc, &initial, &unrelated.p)),
            "Create unrelated buffer failed");
    ProjectionBuffer bindings[] = {{unrelated.p, 0, 640}, {calibration.p, 128, 640}};
    const auto calibration_data = [](float near_clip, float pixels_x = 0, float pixels_y = 0) {
        std::array<unsigned char, 1024> bytes{};
        const auto put = [&bytes](unsigned offset, float value) {
            std::memcpy(bytes.data() + 128 + offset, &value, 4);
        };
        for (unsigned offset : {128u, 148u, 168u, 188u, 192u, 212u, 372u, 436u})
            put(offset, 1);
        put(236, near_clip);
        put(248, -1);
        put(200, 2 * pixels_x / 17);
        put(216, 2 * pixels_y / 3);
        put(260, -1);
        put(264, 1 / near_clip);
        put(328, 17);
        put(332, 3);
        put(336, 1.0f / 17);
        put(340, 1.0f / 3);
        put(376, near_clip);
        put(380, std::numeric_limits<float>::infinity());
        put(456, -1);
        return bytes;
    };
    constexpr std::array<std::array<float, 2>, 3> jitter{{{-.5f, .5f}, {0, 0}, {1, -1}}};
    Readback queue;
    for (unsigned sample = 0; sample < 3; ++sample) {
        frame.sample = sample;
        const auto bytes =
            calibration_data(7.0f * (sample + 1), jitter[sample][0], jitter[sample][1]);
        context.p->UpdateSubresource(calibration.p, 0, nullptr, bytes.data(), 0, 0);
        const auto flags = view_format == DXGI_FORMAT_D24_UNORM_S8_UINT
                               ? D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL
                               : D3D11_CLEAR_DEPTH;
        context.p->ClearDepthStencilView(depth.p, flags, 1.0f / (sample + 1), 222);
        require(queue.enqueue(device.p, context.p, source.p, frame, bindings, 2) ==
                    ReadbackResult::ready,
                "Queueing actual GPU depth failed");
    }
    require(queue.pending() == 3, "GPU queue count incorrect");
    require(queue.enqueue(device.p, context.p, source.p, frame, bindings, 2) ==
                ReadbackResult::full,
            "Full GPU queue overwrote a sample");
    // Flush only belongs to this smoke-test harness. Production polling never
    // flushes/waits; the normal game's Present submits the graphics commands.
    context.p->Flush();
    for (unsigned sample = 0; sample < 3; ++sample) {
        RawFrame raw;
        auto result = ReadbackResult::pending;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (result == ReadbackResult::pending && std::chrono::steady_clock::now() < deadline) {
            result = queue.poll(context.p, raw);
            if (result == ReadbackResult::pending)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(result == ReadbackResult::ready, "GPU readback did not finish");
        require(raw.frame.sample == sample && raw.frame.replay_time == 10,
                "Readback mixed sample IDs or times");
        require(raw.frame.projection.view_valid, "Readback did not retain the view calibration");
        const auto& retained = raw.frame.projection;
        require(retained.view_matrix[0] == 1 && retained.view_matrix[5] == 1 &&
                    retained.view_matrix[10] == 1 && retained.view_matrix[15] == 1,
                "Readback view matrix changed");
        require(retained.position[0] == 0 && retained.up[1] == 1 && retained.forward[2] == -1,
                "Readback camera vectors changed");
        require(retained.projection_matrix[0] == 1 && retained.projection_matrix[5] == 1 &&
                    retained.projection_matrix[11] == 7.0f * (sample + 1) &&
                    retained.projection_matrix[14] == -1,
                "Readback projection matrix changed");
        require(retained.projection_matrix[2] == 2 * jitter[sample][0] / 17 &&
                    retained.projection_matrix[6] == 2 * jitter[sample][1] / 3,
                "GPU readback discarded or mixed temporal projection offsets");
        require(std::abs(retained.near_clip - 7.0 * (sample + 1)) < 1e-3,
                "Readback near clip changed");
        require(!std::isfinite(retained.far_clip), "Readback far clip must stay infinite");
        require(raw.pixels.size() == 17 * 3 * 4, "Padded GPU rows leaked to CPU frame");
        std::vector<float> distance(17 * 3);
        require(convert(raw.pixels.data(), raw.pixels.size(), 17 * 4, 17, 3, raw.format,
                        raw.frame.projection, distance.data(), distance.size()),
                "GPU decode failed");
        for (float z : distance)
            require(std::abs(z - 7.0f * (sample + 1) * (sample + 1)) < .0001f,
                    "GPU depth/projection copies did not preserve the same queued frame");
    }
    RawFrame empty;
    require(queue.poll(context.p, empty) == ReadbackResult::empty, "Drained queue not empty");
    auto wrong = frame;
    wrong.width = 16;
    require(queue.enqueue(device.p, context.p, source.p, wrong, bindings, 2) ==
                ReadbackResult::invalid,
            "Mismatched scene dimensions accepted");
    Com<ID3D11DeviceContext> deferred;
    require(SUCCEEDED(device.p->CreateDeferredContext(0, &deferred.p)),
            "Create deferred context failed");
    require(queue.enqueue(device.p, deferred.p, source.p, frame, bindings, 2) ==
                ReadbackResult::invalid,
            "Deferred-context readback accepted");
    const auto conflict = calibration_data(99);
    context.p->UpdateSubresource(unrelated.p, 0, nullptr, conflict.data(), 0, 0);
    bindings[0].offset = 128;
    require(queue.enqueue(device.p, context.p, source.p, frame, bindings, 2) ==
                ReadbackResult::ready,
            "Could not queue conflicting calibration test");
    context.p->Flush();
    auto conflict_result = ReadbackResult::pending;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (conflict_result == ReadbackResult::pending && std::chrono::steady_clock::now() < limit) {
        conflict_result = queue.poll(context.p, empty);
        if (conflict_result == ReadbackResult::pending)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(conflict_result == ReadbackResult::failed,
            "Conflicting per-view calibrations were resolved by binding order");
    require(queue.error() == HRESULT_FROM_WIN32(ERROR_INVALID_DATA) &&
                std::strstr(queue.diagnostic(), "conflicting camera calibrations") &&
                std::strstr(queue.diagnostic(), "calibration=2/2"),
            "Projection conflict lost its precise failure diagnostic");
    queue.reset();
    require(queue.pending() == 0 && queue.error() == 0, "Reset retained stale GPU slots");
    require(std::strstr(queue.diagnostic(), "none; calibration=0/0 size=0x0"),
            "Reset retained a stale depth failure diagnostic");
    // A duplicate binding that agrees on the projection but disagrees on the
    // retained view must also fail: conflicting calibrations are never
    // resolved by binding order.
    const auto view_base = calibration_data(7.0f);
    auto rotated = view_base;
    const auto view_put = [&rotated](unsigned offset, float value) {
        std::memcpy(rotated.data() + 128 + offset, &value, 4);
    };
    view_put(128, 0);
    view_put(136, 1);
    view_put(160, -1);
    view_put(168, 0);
    view_put(448, -1);
    view_put(456, 0);
    context.p->UpdateSubresource(calibration.p, 0, nullptr, view_base.data(), 0, 0);
    context.p->UpdateSubresource(unrelated.p, 0, nullptr, rotated.data(), 0, 0);
    require(queue.enqueue(device.p, context.p, source.p, frame, bindings, 2) ==
                ReadbackResult::ready,
            "Could not queue conflicting view test");
    context.p->Flush();
    auto view_result = ReadbackResult::pending;
    const auto view_limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (view_result == ReadbackResult::pending &&
           std::chrono::steady_clock::now() < view_limit) {
        view_result = queue.poll(context.p, empty);
        if (view_result == ReadbackResult::pending)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(view_result == ReadbackResult::failed,
            "Conflicting view calibrations were resolved by binding order");
    require(queue.error() == HRESULT_FROM_WIN32(ERROR_INVALID_DATA) &&
                std::strstr(queue.diagnostic(), "conflicting camera calibrations") &&
                std::strstr(queue.diagnostic(), "calibration=2/2"),
            "View conflict lost its precise failure diagnostic");
    queue.reset();
    require(queue.pending() == 0 && queue.error() == 0,
            "Reset retained stale slots after view conflict");
    require(std::strstr(queue.diagnostic(), "none; calibration=0/0 size=0x0"),
            "Reset retained a stale view-conflict diagnostic");
    // Different accepted temporal offsets still describe different views;
    // accepting jitter must not choose one calibration by binding order.
    const auto jitter_a = calibration_data(7, .5f, -.5f);
    const auto jitter_b = calibration_data(7, -.5f, .5f);
    context.p->UpdateSubresource(calibration.p, 0, nullptr, jitter_a.data(), 0, 0);
    context.p->UpdateSubresource(unrelated.p, 0, nullptr, jitter_b.data(), 0, 0);
    require(queue.enqueue(device.p, context.p, source.p, frame, bindings, 2) ==
                ReadbackResult::ready,
            "Could not queue conflicting temporal offsets");
    context.p->Flush();
    auto jitter_result = ReadbackResult::pending;
    const auto jitter_limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (jitter_result == ReadbackResult::pending &&
           std::chrono::steady_clock::now() < jitter_limit) {
        jitter_result = queue.poll(context.p, empty);
        if (jitter_result == ReadbackResult::pending)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(jitter_result == ReadbackResult::failed &&
                queue.error() == HRESULT_FROM_WIN32(ERROR_INVALID_DATA) &&
                std::strstr(queue.diagnostic(), "conflicting camera calibrations"),
            "Conflicting temporal offsets were resolved by binding order");
    queue.reset();
    // Sub-rect crop readback (Case 1 <100% render scale) and 8K (512 MiB cap) admission.
    if (driver == D3D_DRIVER_TYPE_WARP && format == DXGI_FORMAT_R32_TYPELESS) {
        D3D11_TEXTURE2D_DESC sub_desc{};
        sub_desc.Width = 128;
        sub_desc.Height = 96;
        sub_desc.MipLevels = sub_desc.ArraySize = sub_desc.SampleDesc.Count = 1;
        sub_desc.Format = DXGI_FORMAT_R32_TYPELESS;
        sub_desc.Usage = D3D11_USAGE_DEFAULT;
        sub_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        Com<ID3D11Texture2D> sub_tex;
        require(SUCCEEDED(device.p->CreateTexture2D(&sub_desc, nullptr, &sub_tex.p)),
                "Create sub-rect depth failed");
        D3D11_DEPTH_STENCIL_VIEW_DESC sub_dsv_desc{};
        sub_dsv_desc.Format = DXGI_FORMAT_D32_FLOAT;
        sub_dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        Com<ID3D11DepthStencilView> sub_dsv;
        require(SUCCEEDED(device.p->CreateDepthStencilView(sub_tex.p, &sub_dsv_desc, &sub_dsv.p)),
                "Create sub-rect DSV failed");
        context.p->ClearDepthStencilView(sub_dsv.p, D3D11_CLEAR_DEPTH, 0.5f, 0);
        const DepthViewportRect sub_vp{128, 96, 16, 8, 80, 64};
        std::array<unsigned char, 1024> sub_cb{};
        const auto put_s = [&sub_cb](unsigned offset, float value) {
            std::memcpy(sub_cb.data() + 128 + offset, &value, 4);
        };
        for (unsigned offset : {128u, 148u, 168u, 188u, 192u, 212u, 372u, 436u})
            put_s(offset, 1);
        put_s(236, 7.0f);
        put_s(248, -1.0f);
        put_s(260, -1.0f);
        put_s(264, 1.0f / 7.0f);
        put_s(320, 16.0f);
        put_s(324, 8.0f);
        put_s(328, 80.0f);
        put_s(332, 64.0f);
        put_s(336, 1.0f / 80.0f);
        put_s(340, 1.0f / 64.0f);
        put_s(376, 7.0f);
        put_s(380, std::numeric_limits<float>::infinity());
        put_s(456, -1.0f);
        context.p->UpdateSubresource(calibration.p, 0, nullptr, sub_cb.data(), 0, 0);
        ProjectionBuffer sub_bindings[] = {{calibration.p, 128, 640}};
        Frame sub_frame{80, 64, 9, 3.0, {}, 0, sub_vp};
        require(queue.enqueue(device.p, context.p, sub_tex.p, sub_frame, sub_bindings, 1) ==
                    ReadbackResult::ready,
                "Sub-rect depth enqueue failed");
        context.p->Flush();
        RawFrame sub_raw;
        auto sub_res = ReadbackResult::pending;
        const auto sub_end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (sub_res == ReadbackResult::pending && std::chrono::steady_clock::now() < sub_end) {
            sub_res = queue.poll(context.p, sub_raw);
            if (sub_res == ReadbackResult::pending)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(sub_res == ReadbackResult::ready && sub_raw.frame.width == 80 &&
                    sub_raw.frame.height == 64 && sub_raw.pixels.size() == 80 * 64 * 4,
                "Sub-rect depth readback did not crop cleanly to active viewport");
        queue.reset();

        // 8K (7680x4320, 132.7 MiB/frame) must be admitted within the 512 MiB cap.
        D3D11_TEXTURE2D_DESC desc_8k{};
        desc_8k.Width = 7680;
        desc_8k.Height = 4320;
        desc_8k.MipLevels = desc_8k.ArraySize = desc_8k.SampleDesc.Count = 1;
        desc_8k.Format = DXGI_FORMAT_R32_TYPELESS;
        desc_8k.Usage = D3D11_USAGE_DEFAULT;
        desc_8k.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        Com<ID3D11Texture2D> tex_8k;
        require(SUCCEEDED(device.p->CreateTexture2D(&desc_8k, nullptr, &tex_8k.p)),
                "Create 8K depth texture failed");
        Frame frame_8k{7680, 4320, 1, 1.0, {{0, -1, 1.0 / 7.0, 0}, 0, 1}};
        require(queue.enqueue(device.p, context.p, tex_8k.p, frame_8k, nullptr, 0) ==
                    ReadbackResult::ready,
                "8K depth readback was rejected by legacy 128 MiB staging cap");
        queue.reset();
    }
}
}
int main(int argc, char**) {
    try {
        check(D3D_DRIVER_TYPE_WARP, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT);
        check(D3D_DRIVER_TYPE_WARP, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT);
        if (argc > 1) {
            check(D3D_DRIVER_TYPE_HARDWARE, DXGI_FORMAT_R24G8_TYPELESS,
                  DXGI_FORMAT_D24_UNORM_S8_UINT);
            check(D3D_DRIVER_TYPE_HARDWARE, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT);
        }
        std::puts("DX11 depth readback, queue bounds, row pitch and frame identity passed.");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
