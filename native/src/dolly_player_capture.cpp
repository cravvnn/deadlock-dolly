#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <MinHook.h>
#include <array>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <sstream>
#include "dolly_player_capture.hpp"
#include "dolly_player_producers.hpp"
#include "dolly_player_capture_lifecycle.hpp"
#include "dolly_capture_timing.hpp"
#include "dolly_hide.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_map_edit_runtime.hpp"
#include "dolly_player_snapshot.hpp"
#include "dolly_player_matte_capture.hpp"
#include "dolly_player_material_matte.hpp"
#include "dolly_player_vertex_guard.hpp"
#include "dolly_player_sequence_writer.hpp"
#include "dolly_player_scratch.hpp"
#include "dolly_crypto_dx11.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_media.hpp"
#include "dolly_depth_scene.hpp"

namespace dolly::player_capture {
namespace {
constexpr unsigned Capacity = 65536;
struct Event {
    std::uint64_t w[136]{};
};
static_assert(sizeof(Event) == 1088);
struct LazyEventBuffer {
    std::unique_ptr<Event[]> storage;
    std::atomic<Event*> ptr{nullptr};
    std::mutex alloc_mutex;
    Event* ensure() noexcept {
        Event* cur = ptr.load(std::memory_order_acquire);
        if (!cur) {
            std::lock_guard<std::mutex> lock(alloc_mutex);
            cur = ptr.load(std::memory_order_relaxed);
            if (!cur) {
                try {
                    auto fresh = std::make_unique<Event[]>(Capacity);
                    cur = fresh.get();
                    storage = std::move(fresh);
                    ptr.store(cur, std::memory_order_release);
                } catch (...) {
                    return nullptr;
                }
            }
        }
        return cur;
    }
    Event* data() noexcept { return ptr.load(std::memory_order_acquire); }
    const Event* data() const noexcept { return ptr.load(std::memory_order_acquire); }
    Event* get() noexcept { return ptr.load(std::memory_order_acquire); }
    const Event* get() const noexcept { return ptr.load(std::memory_order_acquire); }
    explicit operator bool() const noexcept { return ptr.load(std::memory_order_acquire) != nullptr; }
    Event& operator[](std::size_t i) noexcept { return ptr.load(std::memory_order_acquire)[i]; }
    const Event& operator[](std::size_t i) const noexcept { return ptr.load(std::memory_order_acquire)[i]; }
};
LazyEventBuffer events;
CaptureEventSlots<Capacity> eventSlots;
std::array<std::atomic<bool>, Capacity> completed{};
std::atomic<unsigned> used{0}, dropped{0};
CaptureDrainOwnership captureOwnership;
std::atomic<bool> armed{false}, samplingDone{false}, captureActive{false};
std::atomic<double> authoredReplayTime{-1.0};
ULONGLONG drainStarted = 0;
std::uintptr_t sceneBase = 0;
Producer original = nullptr;
ProducerSeptember originalSeptember = nullptr;
bool septemberScene = false;
SceneLayout sceneLayout{};
const SceneProfile* sceneProfile = nullptr;
std::atomic<PoseObserver> poseObserver{nullptr};
std::atomic<SceneWorldObserver> sceneWorldObserver{nullptr};
std::atomic<ParticleEffectSnapshotFn> particleSnapshotFn{nullptr};
std::atomic<EntityHandleResolverFn> entityHandleResolverFn{nullptr};
bool configured = false, hashesOk = false, attempted = false, captured = false,
     producerInstalled = false;
std::atomic<bool> wantDrawHooks{false};
std::atomic<int> drawHooks{0};
constexpr unsigned HideSlots = 8192;
std::atomic<std::uint32_t> hiddenHandle{0};
std::atomic<std::uint32_t> hiddenOther{0};
std::atomic<std::uint32_t> stageHidden{0};
std::atomic<bool> hidingActive{false};
std::atomic<unsigned> hiddenDrawsSeen{0}, hiddenDrawsSkipped{0}, hiddenSetCalls{0},
    hiddenClearCalls{0}, hiddenProbeCalls{0};
std::atomic<std::uint64_t> hiddenLastSetFrame{0}, hiddenLastClearFrame{0};
std::atomic<unsigned> hiddenLastSetSite{0}, hiddenLastClearSite{0};
std::atomic<unsigned> hiddenSiteCounts[16]{};
std::array<std::atomic<std::uint64_t>, HideSlots> hideOwners{};
std::array<std::atomic<std::uint64_t>, HideSlots> hideRecords{};

// Draw-level Cryptomatte v1.2.0 runtime state.
struct CryptoSlot {
    std::atomic<std::uint64_t> frame_owner{0};   // (engineFrame << 32) | owner
    std::atomic<std::uintptr_t> scene_obj{0};
    std::atomic<std::uint64_t> fingerprint{0};
};
std::array<CryptoSlot, HideSlots> cryptoSlots{};
std::mutex stageMapMutex;
std::array<StageObjectTag, 64> stageMap{};
std::size_t stageMapCount = 0;

std::atomic<bool> gCryptoArmed{false};
std::atomic<bool> gHeroMatteArmed{false};
std::atomic<std::uint32_t> gCryptoMask{0};
std::atomic<std::uint32_t> gCryptoUniqueIds{0};
std::atomic<bool> gCryptoOverflow{false};
std::atomic<ID3D11DeviceContext*> gCryptoImmediate{nullptr};
std::mutex gCryptoMutex;
crypto_dx11::Accumulator gCryptoAccum;
crypto::IdRegistry gCryptoRegistry;
ID3D11Texture2D* gCryptoSceneDsvTex = nullptr;
void set_crypto_scene_dsv_tex(ID3D11Texture2D* tex) noexcept {
    if (tex == gCryptoSceneDsvTex)
        return;
    if (tex)
        tex->AddRef();
    if (gCryptoSceneDsvTex)
        gCryptoSceneDsvTex->Release();
    gCryptoSceneDsvTex = tex;
}
std::uint32_t gCryptoSceneW = 0;
std::uint32_t gCryptoSceneH = 0;
bool gCryptoOnSceneTarget = false;
bool gCryptoOnHdrTarget = false;
bool gCryptoSampleBegun = false;
std::uint32_t gCryptoSamplesDeposited = 0;
thread_local bool gCryptoInDraw = false;

struct HeroMatteGpu {
    ID3D11Device* device = nullptr;
    ID3D11Texture2D* tex = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11BlendState* blend = nullptr;
    ID3D11DepthStencilState* dss_equal = nullptr;
    ID3D11DepthStencilState* dss_greater_eq = nullptr;
    ID3D11DepthStencilState* dss_less_eq = nullptr;
    ID3D11DepthStencilState* dss_disabled = nullptr;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool cleared_this_frame = false;
    std::uint32_t idle_frames = 0;
    std::array<std::uint32_t, 64> slot_uids{};
    std::uint8_t slot_count = 0;

    void release() noexcept {
        if (srv) srv->Release();
        if (rtv) rtv->Release();
        if (tex) tex->Release();
        if (ps) ps->Release();
        if (cb) cb->Release();
        if (blend) blend->Release();
        if (dss_equal) dss_equal->Release();
        if (dss_greater_eq) dss_greater_eq->Release();
        if (dss_less_eq) dss_less_eq->Release();
        if (dss_disabled) dss_disabled->Release();
        srv = nullptr;
        rtv = nullptr;
        tex = nullptr;
        ps = nullptr;
        cb = nullptr;
        blend = nullptr;
        dss_equal = nullptr;
        dss_greater_eq = nullptr;
        dss_less_eq = nullptr;
        dss_disabled = nullptr;
        device = nullptr;
        width = 0;
        height = 0;
        cleared_this_frame = false;
        idle_frames = 0;
        slot_count = 0;
    }

    std::uint8_t slot_for(std::uint32_t uid) noexcept {
        if (uid == 0u)
            return 0u;
        for (std::uint8_t i = 0; i < slot_count; ++i)
            if (slot_uids[i] == uid)
                return static_cast<std::uint8_t>(i + 1u);
        if (slot_count >= 63u)
            return 63u;
        slot_uids[slot_count] = uid;
        return ++slot_count;
    }

    std::uint8_t find_slot(std::uint32_t uid) const noexcept {
        if (uid == 0u)
            return 0u;
        for (std::uint8_t i = 0; i < slot_count; ++i)
            if (slot_uids[i] == uid)
                return static_cast<std::uint8_t>(i + 1u);
        return 0u;
    }

    bool prepare(ID3D11Device* dev, std::uint32_t w, std::uint32_t h) noexcept {
        if (!dev || w == 0 || h == 0)
            return false;
        if (device == dev && tex && rtv && srv && ps && cb && blend &&
            dss_equal && dss_greater_eq && dss_less_eq && dss_disabled &&
            width == w && height == h)
            return true;
        if (device != dev)
            release();
        device = dev;
        if (!tex || width != w || height != h) {
            if (srv) { srv->Release(); srv = nullptr; }
            if (rtv) { rtv->Release(); rtv = nullptr; }
            if (tex) { tex->Release(); tex = nullptr; }
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w;
            td.Height = h;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8_UINT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)))
                return false;
            if (FAILED(dev->CreateRenderTargetView(tex, nullptr, &rtv)) ||
                FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) {
                release();
                return false;
            }
            width = w;
            height = h;
        }
        if (!ps) {
            static const char* kMattePs =
                "cbuffer HeroSlotCB : register(b13) { uint4 slotId; };\n"
                "uint PSMain() : SV_Target { return slotId.x; }\n";
            ID3DBlob* blob = nullptr;
            ID3DBlob* err = nullptr;
            const HRESULT hr = D3DCompile(kMattePs, std::strlen(kMattePs), "hero_matte_ps.hlsl",
                                          nullptr, nullptr, "PSMain", "ps_5_0",
                                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
            if (err)
                err->Release();
            if (FAILED(hr) || !blob)
                return false;
            const HRESULT chr = dev->CreatePixelShader(blob->GetBufferPointer(),
                                                       blob->GetBufferSize(), nullptr, &ps);
            blob->Release();
            if (FAILED(chr))
                return false;
        }
        if (!cb) {
            D3D11_BUFFER_DESC cbd{};
            cbd.ByteWidth = 16;
            cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(dev->CreateBuffer(&cbd, nullptr, &cb)))
                return false;
        }
        if (!blend) {
            D3D11_BLEND_DESC bd{};
            bd.RenderTarget[0].BlendEnable = FALSE;
            bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            if (FAILED(dev->CreateBlendState(&bd, &blend)))
                return false;
        }
        auto make_ds = [&](BOOL enable, D3D11_COMPARISON_FUNC func,
                           ID3D11DepthStencilState** out) -> bool {
            if (*out)
                return true;
            D3D11_DEPTH_STENCIL_DESC dsd{};
            dsd.DepthEnable = enable;
            dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
            dsd.DepthFunc = func;
            return SUCCEEDED(dev->CreateDepthStencilState(&dsd, out));
        };
        if (!make_ds(TRUE, D3D11_COMPARISON_EQUAL, &dss_equal) ||
            !make_ds(TRUE, D3D11_COMPARISON_GREATER_EQUAL, &dss_greater_eq) ||
            !make_ds(TRUE, D3D11_COMPARISON_LESS_EQUAL, &dss_less_eq) ||
            !make_ds(FALSE, D3D11_COMPARISON_ALWAYS, &dss_disabled))
            return false;
        return true;
    }
};
HeroMatteGpu gHeroMatte{};
std::atomic<unsigned> stageHideVerified{0}, stageHideRecycled{0}, stageHideUnverified{0};
std::atomic<unsigned> hideAuditRemaining{0}, hideAuditDraws{0}, hideAuditOtherSlot{0};
std::atomic<unsigned> hideAuditWindow{0};
std::atomic<unsigned> hideAuditSlots[32]{};
std::atomic<bool> producerHideRequested{false};
const GUID LayoutKey = {
    0x7c6ea90b, 0xc290, 0x4f0c, {0xa7, 0x76, 0x9b, 0xc9, 0x2e, 0x51, 0xd4, 0x06}};
struct LayoutInfo {
    std::uint64_t w[8]{};
};
std::atomic<bool> layoutRequested{false};
using CreateLayout = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_INPUT_ELEMENT_DESC*,
                                                 UINT, const void*, SIZE_T, ID3D11InputLayout**);
CreateLayout originalLayout = nullptr;
const GUID ShaderKey = {
    0xb1a1d260, 0xa73c, 0x46ae, {0x82, 0x49, 0x4e, 0x4a, 0x27, 0xfa, 0x61, 0xd4}};
const GUID VertexBytesKey = {
    0x369a0c21, 0xef10, 0x4a0c, {0xac, 0xa5, 0x92, 0x79, 0x37, 0x21, 0xab, 0x08}};
struct ShaderInfo {
    std::uint64_t w[8]{};
};
using CreateShader = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T,
                                                 ID3D11ClassLinkage*, ID3D11VertexShader**);
CreateShader originalShader = nullptr;
HRESULT STDMETHODCALLTYPE shader_hook(ID3D11Device* device, const void* bytes, SIZE_T length,
                                      ID3D11ClassLinkage* linkage, ID3D11VertexShader** output);

const GUID PixelBytesKey = {
    0x4fa14e83, 0xd077, 0x4773, {0x9d, 0x31, 0x31, 0x63, 0xd1, 0x5f, 0x17, 0x82}};
using CreatePixel = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T,
                                                ID3D11ClassLinkage*, ID3D11PixelShader**);
CreatePixel originalPixel = nullptr;
HRESULT STDMETHODCALLTYPE pixel_hook(ID3D11Device* device, const void* bytes, SIZE_T length,
                                     ID3D11ClassLinkage* linkage, ID3D11PixelShader** output) {
    const auto hr = originalPixel(device, bytes, length, linkage, output);
    if (SUCCEEDED(hr) && output && *output && bytes && length >= 36 &&
        length <= 1024 * 1024 && !linkage)
        (*output)->SetPrivateData(PixelBytesKey, static_cast<UINT>(length), bytes);
    return hr;
}

HRESULT STDMETHODCALLTYPE layout_hook(ID3D11Device* device, const D3D11_INPUT_ELEMENT_DESC* desc,
                                      UINT count, const void* bytes, SIZE_T length,
                                      ID3D11InputLayout** output) {
    const auto hr = originalLayout(device, desc, count, bytes, length, output);
    if (FAILED(hr) || !output || !*output || !desc || count > 32)
        return hr;
    LayoutInfo info{};
    info.w[0] = 1;
    for (UINT i = 0; i < count; ++i)
        if (desc[i].SemanticName && _stricmp(desc[i].SemanticName, "TEXCOORD") == 0 &&
            desc[i].SemanticIndex == 13) {
            ++info.w[1];
            info.w[2] = desc[i].InputSlot;
            info.w[3] = desc[i].Format;
            info.w[4] = desc[i].AlignedByteOffset;
            info.w[5] = desc[i].InputSlotClass;
            info.w[6] = desc[i].InstanceDataStepRate;
        }
    ID3D11ShaderReflection* reflection = nullptr;
    if (SUCCEEDED(D3DReflect(bytes, length, __uuidof(ID3D11ShaderReflection),
                             reinterpret_cast<void**>(&reflection)))) {
        D3D11_SHADER_DESC shader{};
        if (SUCCEEDED(reflection->GetDesc(&shader)))
            for (UINT i = 0; i < shader.InputParameters; ++i) {
                D3D11_SIGNATURE_PARAMETER_DESC param{};
                if (FAILED(reflection->GetInputParameterDesc(i, &param)))
                    continue;
                if (param.SemanticName && _stricmp(param.SemanticName, "TEXCOORD") == 0 &&
                    param.SemanticIndex == 13)
                    info.w[7] |= param.Mask;
            }
        reflection->Release();
    }
    (*output)->SetPrivateData(LayoutKey, sizeof(info), &info);
    return hr;
}

HRESULT STDMETHODCALLTYPE shader_hook(ID3D11Device* device, const void* bytes, SIZE_T length,
                                      ID3D11ClassLinkage* linkage, ID3D11VertexShader** output) {
    const auto hr = originalShader(device, bytes, length, linkage, output);
    if (FAILED(hr) || !output || !*output)
        return hr;
    if (!linkage && bytes && length >= 36 && length <= 1024 * 1024)
        (*output)->SetPrivateData(VertexBytesKey, static_cast<UINT>(length), bytes);
    ShaderInfo info{};
    info.w[0] = 1;
    ID3D11ShaderReflection* reflection = nullptr;
    const auto reflected = D3DReflect(bytes, length, __uuidof(ID3D11ShaderReflection),
                                      reinterpret_cast<void**>(&reflection));
    info.w[1] = static_cast<std::uint32_t>(reflected);
    if (SUCCEEDED(reflected)) {
        D3D11_SHADER_DESC desc{};
        if (SUCCEEDED(reflection->GetDesc(&desc))) {
            for (UINT i = 0; i < desc.InputParameters; ++i) {
                D3D11_SIGNATURE_PARAMETER_DESC param{};
                if (SUCCEEDED(reflection->GetInputParameterDesc(i, &param)) && param.SemanticName &&
                    _stricmp(param.SemanticName, "TEXCOORD") == 0 && param.SemanticIndex == 13) {
                    ++info.w[2];
                    info.w[3] = param.Register;
                    info.w[4] = param.ReadWriteMask;
                }
            }
            for (UINT i = 0; i < desc.BoundResources; ++i) {
                D3D11_SHADER_INPUT_BIND_DESC binding{};
                if (SUCCEEDED(reflection->GetResourceBindingDesc(i, &binding)) &&
                    binding.BindPoint == 1 && binding.Type == D3D_SIT_STRUCTURED) {
                    info.w[5] = 1;
                    info.w[6] = binding.Type;
                    info.w[7] = binding.BindCount;
                }
            }
        }
        reflection->Release();
    }
    (*output)->SetPrivateData(ShaderKey, sizeof(info), &info);
    return hr;
}
std::wstring directory;
std::wstring captureDirectory;
std::string scratchHex;
bool sequenceV4 = false;
bool scratchReady = false;
ULONGLONG started = 0;
std::uint32_t startFrame = 0;
std::atomic<std::uint64_t> presentEpoch{0};
std::uint64_t startPresent = 0;
std::array<std::uint32_t, 24> allowedHandles{};
unsigned allowedCount = 0;
std::string lastMarker, captureRequest;
unsigned captureFps = 60;
double captureSpeed = 1.0;
struct GpuSlot {
    GpuSnapshot snapshot;
    bool used = false, pending = false, mismatch = false;
    bool verified = false, redirected = false;
    std::uint32_t owner = 0;
    std::uint64_t startEvent = 0, drawEvent = 0;
    ULONGLONG polled = 0;
};
// Ownership staging is 36 bytes/draw. Bound each of the three frame slots to
// 128 outstanding proofs per image (13824 staging bytes total). Validated,
// redirected draws release their proof slots without discarding image pixels.
constexpr unsigned AggregateDrawLimit = 128;
constexpr unsigned SequenceRing = 3;
constexpr unsigned SequenceMaxCap = 2000000;
std::array<GpuSlot, SequenceRing * AggregateDrawLimit> gpuSlots;
struct MatteSlot {
    MatteCapture capture;
    bool attempted = false;
    std::uint64_t draw = 0, event = 0;
    ULONGLONG polled = 0;
};
std::array<MatteSlot, SequenceRing * AggregateDrawLimit> mattes;
bool matteMode = false, meshMode = false, materialMode = false, occlusionMode = false,
     guardMode = false, colorMode = false, aggregateMode = false;
std::uint64_t meshFrame = 0, meshProducerFrame = 0;
bool meshFrameSet = false;
struct ColorFrame {
    MatteCapture capture;
    CaptureImageClock clock;
    std::uint64_t generation = 0;
    bool prepared = false, sealed = false, truncated = false, sceneObserved = false,
         statsReported = false;
    unsigned draws = 0;
    std::uint64_t first = 0, last = 0, epoch = 0;
    std::uint64_t header[8]{};
    ULONGLONG polled = 0;
};
std::array<ColorFrame, SequenceRing> colorFrames;
std::atomic<std::uint64_t> captureGeneration{0};
unsigned colorIndex = 0;
bool sequenceMode = false, sequenceV2 = false, sequenceV3 = false;
ProducerCaptureState producerCapture;
double lastSealedReplayTime = -1.0;
unsigned sequenceCap = 2, framesSealed = 0, framesWritten = 0, framesDropped = 0;
bool playersOnly = false;
bool npcsOnly = false;
std::uint32_t ownerFieldOffset = 0;
std::uint32_t sceneNodeFieldOffset = 0;
std::uint32_t parentFieldOffset = 0;
// Reserved non-zero owner tag for C_OP_RenderModels CSceneObjects proven
// attached to a live CitadelPlayerPawn (e.g. hanging soul bag / carried urn).
constexpr std::uint32_t kPlayerParticleOwner = 0x7F000001u;
// Reserved non-collision owner handle for hidden interactive map pieces.
constexpr std::uint32_t kHiddenMapPieceOwner = 0xFFFFFFFCu;
std::atomic<bool> mapPieceHideSeen{false};
std::atomic<std::uint32_t> mapPieceHideFrame{0};
std::atomic<bool> sequenceStall{false};
std::atomic<const char*> sequenceStallReason{nullptr};
void stall_sequence(const char* reason) noexcept {
    const char* none = nullptr;
    sequenceStallReason.compare_exchange_strong(none, reason, std::memory_order_acq_rel);
    sequenceStall = true;
}
bool sequenceCadenceLost = false;
bool sequenceWriterSlow = false;
unsigned sequenceSlotWaits = 0, sequenceSlotTimeouts = 0;
ULONGLONG sequenceSlotWaitMax = 0;
struct ImageAdmissionFailure {
    const char* reason = nullptr;
    double phase = -1, pinned_phase = -1, previous = -1;
    std::uint64_t epoch = 0, generation = 0, pinned_generation = 0;
} firstImageFailure;
ULONGLONG firstSeal = 0, lastSeal = 0;
ULONGLONG lastGpuPollMs = 0;
unsigned producerProbeCount = 0;
unsigned drawProbeCount = 0;
unsigned captureLogCount = 0;
bool timelineStarted = false;
SequenceWriter* sequenceWriterInstance = nullptr;
SequenceWriter& sequence_writer() noexcept {
    if (!sequenceWriterInstance)
        sequenceWriterInstance = new SequenceWriter();
    return *sequenceWriterInstance;
}
bool sequenceWriterReady = false;
std::atomic<unsigned> pacingStage{0}, pacingSealed{0};
std::atomic<std::uint64_t> pacingRetired{0}, pacingProgressMs{0};
std::atomic<std::uint64_t> activeFramesWritten{0}, activeFirstQpc{0}, activeQpcFreq{0};
void pacing_progress() noexcept {
    pacingRetired.fetch_add(1, std::memory_order_relaxed);
    pacingProgressMs.store(GetTickCount64(), std::memory_order_release);
}
void publish_pacing() noexcept {
    if (!sequenceV3 || captureRequest.empty() || !sequenceWriterReady)
        return;
    static ULONGLONG last = 0;
    const auto now = GetTickCount64();
    // Terminal state is the final publication: no later tick retries it.
    // Never let the progress rate limit hide a fast failure/completion.
    if (!captured && now - last < 250)
        return;
    last = now;
    const auto progress = (std::min)(
        std::uint64_t(now), (std::max)(pacingProgressMs.load(), sequence_writer().progress_ms()));
    const char* stage = captured                  ? "complete"
                        : samplingDone.load()     ? "finishing"
                        : pacingStage.load() == 1 ? "storage"
                        : pacingStage.load() == 2 ? "gpu"
                                                  : "capture";
    try {
        const auto path = directory + L"dolly_owner_pacing.txt";
        const auto tmp = path + L".tmp";
        std::ofstream out(tmp, std::ios::trunc);
        out << "{\"format\":1,\"request\":\"" << captureRequest
            << "\",\"pid\":" << GetCurrentProcessId() << ",\"heartbeat\":" << now
            << ",\"progress_ms\":" << progress << ",\"stage\":\"" << stage
            << "\",\"written\":" << sequence_writer().written()
            << ",\"sealed\":" << pacingSealed.load() << ",\"cap\":" << sequenceCap
            << ",\"bytes\":" << sequence_writer().bytes_written()
            << ",\"progress\":" << (pacingRetired.load() + sequence_writer().progress())
            << ",\"error\":" << ((sequenceStall.load() || sequence_writer().error()) ? 1 : 0)
            << "}";
        out.close();
        if (out)
            MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    } catch (...) {
    }
}
struct FrameMeta {
    double replay_time = -1.0;
    std::uint64_t epoch = 0, draws = 0, first = 0, last = 0, wall_ms = 0, delta_ms = 0;
};
std::vector<FrameMeta> frameMeta;
void release_draw_slot(unsigned index) noexcept {
    auto& gpu = gpuSlots[index];
    if (sequenceV3 && gpu.used) {
        if (gpu.startEvent)
            eventSlots.release(static_cast<unsigned>(gpu.startEvent - 1));
        if (gpu.drawEvent)
            eventSlots.release(static_cast<unsigned>(gpu.drawEvent - 1));
    }
    gpu.snapshot.abandon();
    gpu.used = gpu.pending = gpu.mismatch = false;
    gpu.verified = gpu.redirected = false;
    gpu.owner = 0;
    gpu.startEvent = gpu.drawEvent = 0;
    gpu.polled = 0;
    auto& matte = mattes[index];
    matte.attempted = false;
    matte.draw = matte.event = 0;
}
void release_frame_slots(unsigned ring) noexcept {
    const unsigned first = ring * AggregateDrawLimit;
    for (unsigned i = 0; i < AggregateDrawLimit; ++i)
        release_draw_slot(first + i);
}
GpuSlot* available_draw_slot(unsigned firstSlot, unsigned drawLimit) noexcept {
    for (unsigned i = firstSlot; i < firstSlot + drawLimit; ++i)
        if (!gpuSlots[i].used ||
            (sequenceV3 && aggregateMode && capture_snapshot_reusable(
                gpuSlots[i].pending, gpuSlots[i].verified,
                gpuSlots[i].redirected, gpuSlots[i].mismatch))) {
            if (gpuSlots[i].used)
                release_draw_slot(i);
            return &gpuSlots[i];
        }
    return nullptr;
}
CapturePendingImage pending_image(const ColorFrame& slot) noexcept {
    return {slot.clock,
            slot.generation,
            slot.epoch,
            slot.draws,
            slot.prepared,
            slot.sealed,
            slot.truncated || sequenceStall.load(std::memory_order_acquire) || sequenceCadenceLost,
            slot.sceneObserved};
}
void note_image_failure(const char* reason, double phase, const ColorFrame& slot) noexcept {
    if (!firstImageFailure.reason)
        firstImageFailure = {reason, phase, slot.clock.phase, lastSealedReplayTime,
            presentEpoch.load(std::memory_order_acquire),
            captureGeneration.load(std::memory_order_acquire), slot.generation};
}
bool any_frame_pending() noexcept {
    if (captureOwnership.prepared_pending())
        return true;
    for (const auto& slot : colorFrames)
        if (slot.capture.pending)
            return true;
    return false;
}
bool any_snapshot_pending() noexcept {
    for (const auto& slot : gpuSlots)
        if (slot.pending)
            return true;
    return false;
}
bool ring_snapshots_pending(unsigned ring) noexcept {
    const unsigned first = ring * AggregateDrawLimit;
    for (unsigned i = 0; i < AggregateDrawLimit; ++i)
        if (gpuSlots[first + i].pending)
            return true;
    return false;
}
void retire_failed_images() noexcept {
    if (sequenceV3 && sequenceStall) {
        for (unsigned ring = 0; ring < SequenceRing; ++ring) {
            auto& slot = colorFrames[ring];
            if (slot.prepared && !slot.capture.pending && !ring_snapshots_pending(ring)) {
                slot.prepared = false;
                captureOwnership.image_retired();
            }
        }
    }
}
bool sequence_readbacks_drained() noexcept {
    return sequenceV2 && sequenceWriterReady && !captureOwnership.prepared_pending() &&
           (sequenceStall || framesWritten >= framesSealed) && !any_frame_pending() &&
           !any_snapshot_pending();
}
thread_local std::uint64_t pendingMatteDraw = 0;
thread_local std::uint64_t pendingMatteGeneration = 0;
thread_local unsigned pendingMatteSlot = 0;
unsigned dbg[24]{};
std::uint64_t lastDrawEpoch = 0;
unsigned blendOver = 0, blendDarken = 0, blendOther = 0, blendSkip = 0;
unsigned recordValid = 0, recordInvalid = 0, validateStall = 0;
unsigned publishCalls = 0, publishValid = 0;
double maxAuthored = -1.0, lastAuthored = -1.0;
ULONGLONG lastAuthoredTick = 0, lastAdvancedTick = 0;
std::atomic<std::uintptr_t> firstPresentDevice{0}, lastPresentDevice{0};
std::atomic<unsigned> presentDeviceChanges{0};
std::atomic<unsigned long long> drawHookCalls{0}, producerCalls{0}, producerKnownCalls{0};
ULONGLONG lastTimeline = 0;

template <class T> bool read(std::uintptr_t address, T& output) noexcept {
    if (address < 0x10000 || address > 0x00007fffffffffffULL - sizeof(T))
        return false;
    __try {
        std::memcpy(&output, reinterpret_cast<const void*>(address), sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::memset(&output, 0, sizeof(T));
        return false;
    }
}
template <class T> T value(std::uintptr_t address) noexcept {
    T v{};
    read(address, v);
    return v;
}
std::uintptr_t module_base_of(std::uintptr_t address) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)))
        return 0;
    return reinterpret_cast<std::uintptr_t>(info.AllocationBase);
}
bool read_rtti_name(std::uintptr_t descriptor, char (&name)[160]) noexcept {
    name[0] = '\0';
    const std::uintptr_t addr = descriptor + 0x10;
    if (addr < 0x10000 || addr > 0x00007fffffffffffULL - sizeof(name))
        return false;
    __try {
        const auto* src = reinterpret_cast<const char*>(addr);
        for (unsigned i = 0; i < sizeof(name) - 1; ++i) {
            const char c = src[i];
            name[i] = c;
            if (!c)
                return i > 0;
        }
        name[sizeof(name) - 1] = '\0';
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        name[0] = '\0';
        return false;
    }
}
bool class_name_from(std::uintptr_t descriptor, const char* needle) noexcept {
    char name[160]{};
    return read_rtti_name(descriptor, name) && std::strstr(name, needle) != nullptr;
}
constexpr std::uint8_t kVtableClassPlayer = 1u;
constexpr std::uint8_t kVtableClassNpc = 2u;
std::uint8_t classify_vtable_rtti(std::uintptr_t vtable) noexcept {
    if (!vtable || vtable < 0x10000)
        return 0u;
    const auto base = module_base_of(vtable);
    if (!base)
        return 0u;
    const auto absolute = value<std::uintptr_t>(vtable - 8);
    std::int32_t relative = 0;
    if (!read(vtable - 8, relative))
        return 0u;
    const std::uintptr_t locators[3] = {absolute, base + static_cast<std::intptr_t>(relative),
                                        vtable - 8 + static_cast<std::intptr_t>(relative)};
    for (auto locator : locators) {
        if (!locator || locator < 0x10000)
            continue;
        std::uint32_t signature = 0;
        if (!read(locator, signature) || signature != 1)
            continue;
        std::int32_t type_relative = 0;
        if (!read(locator + 0xc, type_relative))
            continue;
        const std::uintptr_t descriptors[2] = {base + static_cast<std::intptr_t>(type_relative),
                                               locator + 0xc +
                                                   static_cast<std::intptr_t>(type_relative)};
        for (auto descriptor : descriptors) {
            char name[160]{};
            if (!read_rtti_name(descriptor, name))
                continue;
            if (std::strstr(name, "CitadelPlayerPawn") != nullptr)
                return kVtableClassPlayer;
            if (std::strstr(name, "NPC_") != nullptr ||
                std::strstr(name, "CitadelNPC") != nullptr ||
                std::strstr(name, "BaseNPC") != nullptr ||
                std::strstr(name, "Trooper") != nullptr ||
                std::strstr(name, "Boss") != nullptr ||
                std::strstr(name, "Sentry") != nullptr ||
                std::strstr(name, "Turret") != nullptr)
                return kVtableClassNpc;
            continue;
        }
    }
    return 0u;
}
struct VtableClassEntry {
    std::uintptr_t vtable = 0;
    std::uint8_t bits = 0;
};
constexpr std::size_t kVtableCacheSize = 256;
std::array<VtableClassEntry, kVtableCacheSize> gVtableClassCache{};
std::mutex gVtableClassMutex;
std::uint8_t lookup_vtable_class_bits(std::uintptr_t vtable) noexcept {
    if (!vtable || vtable < 0x10000)
        return 0u;
    const std::size_t slot = ((vtable >> 4) ^ (vtable >> 13)) & (kVtableCacheSize - 1);
    {
        std::lock_guard<std::mutex> lock(gVtableClassMutex);
        if (gVtableClassCache[slot].vtable == vtable)
            return gVtableClassCache[slot].bits;
    }
    const std::uint8_t bits = classify_vtable_rtti(vtable);
    {
        std::lock_guard<std::mutex> lock(gVtableClassMutex);
        gVtableClassCache[slot] = {vtable, bits};
    }
    return bits;
}
// MSVC x64 RTTI stores image-relative offsets in the vtable's -1 slot and in
// the complete object locator. Resolve against the module base, and also
// accept a self-relative layout, so a toolchain change cannot blind us.
bool class_name_contains(std::uintptr_t object, const char* needle) noexcept {
    if (!object)
        return false;
    const auto vtable = value<std::uintptr_t>(object);
    if (!vtable || vtable < 0x10000)
        return false;
    const auto base = module_base_of(vtable);
    if (!base)
        return false;
    const auto absolute = value<std::uintptr_t>(vtable - 8);
    std::int32_t relative = 0;
    if (!read(vtable - 8, relative))
        return false;
    const std::uintptr_t locators[3] = {absolute, base + static_cast<std::intptr_t>(relative),
                                        vtable - 8 + static_cast<std::intptr_t>(relative)};
    for (auto locator : locators) {
        if (!locator || locator < 0x10000)
            continue;
        std::uint32_t signature = 0;
        if (!read(locator, signature) || signature != 1)
            continue;
        std::int32_t type_relative = 0;
        if (!read(locator + 0xc, type_relative))
            continue;
        const std::uintptr_t descriptors[2] = {base + static_cast<std::intptr_t>(type_relative),
                                               locator + 0xc +
                                                   static_cast<std::intptr_t>(type_relative)};
        for (auto descriptor : descriptors)
            if (class_name_from(descriptor, needle))
                return true;
    }
    return false;
}
struct OwnerClass {
    std::uint32_t handle = 0;
    bool player = false;
};
std::array<OwnerClass, 256> ownerClasses{};
std::mutex ownerClassMutex;
unsigned ownerClassCount = 0, ownerClassRotate = 0;
std::atomic<unsigned> ownerClassPlayerVersion{0};
unsigned discoveredLinkOffset = 0, discoveredLinkDelta = 0;
std::atomic<unsigned> discoveredLinkOffsetAtomic{0};
std::uintptr_t stageHiddenPawnEntity = 0;
bool entity_matches_capture_class(std::uintptr_t entity) noexcept {
    if (!entity)
        return false;
    const auto vtable = value<std::uintptr_t>(entity);
    const std::uint8_t bits = lookup_vtable_class_bits(vtable);
    if (!npcsOnly)
        return (bits & kVtableClassPlayer) != 0;
    return (bits & kVtableClassNpc) != 0;
}
bool node_resolves_to_player(std::uintptr_t node, bool allow_parent,
                             std::uintptr_t* out_pawn = nullptr) noexcept {
    if (node < 0x10000 || !ownerFieldOffset)
        return false;
    const unsigned max_hops = (allow_parent && parentFieldOffset) ? 8u : 1u;
    std::uintptr_t cur = node;
    for (unsigned hop = 0; hop < max_hops && cur >= 0x10000; ++hop) {
        const auto entity = value<std::uintptr_t>(cur + ownerFieldOffset);
        if (entity >= 0x10000 &&
            (!sceneNodeFieldOffset || value<std::uintptr_t>(entity + sceneNodeFieldOffset) == cur) &&
            entity_matches_capture_class(entity)) {
            if (out_pawn)
                *out_pawn = entity;
            return true;
        }
        if (!allow_parent || !parentFieldOffset)
            break;
        const auto next = value<std::uintptr_t>(cur + parentFieldOffset);
        if (next < 0x10000 || next == cur)
            break;
        cur = next;
    }
    return false;
}
bool entity_is_player(std::uintptr_t entity, std::uintptr_t* out_pawn = nullptr) noexcept {
    if (entity < 0x10000 || !ownerFieldOffset || !sceneNodeFieldOffset)
        return false;
    const auto node = value<std::uintptr_t>(entity + sceneNodeFieldOffset);
    if (node < 0x10000 || value<std::uintptr_t>(node + ownerFieldOffset) != entity)
        return false;
    return node_resolves_to_player(node, true, out_pawn);
}
bool classifies_as_player(std::uintptr_t scene, unsigned link_offset, unsigned delta,
                          bool allow_parent = false,
                          std::uintptr_t* out_pawn = nullptr) noexcept {
    if (!scene)
        return false;
    const auto link = value<std::uintptr_t>(scene + link_offset);
    if (!link || link < 0x10000 || link < delta)
        return false;
    return node_resolves_to_player(link - delta, allow_parent, out_pawn);
}
bool owner_is_player(std::uint32_t handle, std::uintptr_t scene) noexcept {
    if (handle == scene_sandbox::kSandboxPlayersOwner)
        return !npcsOnly;
    const std::uint32_t stage = stageHidden.load(std::memory_order_relaxed);
    if (stage && handle == stage) {
        if (scene && playersOnly) {
            std::lock_guard<std::mutex> ownerLock(ownerClassMutex);
            if (discoveredLinkOffset && !stageHiddenPawnEntity) {
                std::uintptr_t pawn = 0;
                if (classifies_as_player(scene, discoveredLinkOffset, discoveredLinkDelta, false,
                                         &pawn))
                    stageHiddenPawnEntity = pawn;
            }
        }
        return false;
    }
    if (!playersOnly) {
        for (unsigned n = 0; n < allowedCount; ++n)
            if (handle == allowedHandles[n])
                return true;
        return false;
    }
    if (handle == 0 || handle == scene_sandbox::kNoOwner)
        return false;
    std::lock_guard<std::mutex> ownerLock(ownerClassMutex);
    for (unsigned i = 0; i < ownerClassCount; ++i)
        if (ownerClasses[i].handle == handle)
            return ownerClasses[i].player;
    bool player = false;
    std::uintptr_t pawn = 0;
    {
        if (discoveredLinkOffset) {
            player = classifies_as_player(scene, discoveredLinkOffset, discoveredLinkDelta, true,
                                          &pawn);
            if (player && stage && stageHiddenPawnEntity && pawn == stageHiddenPawnEntity)
                player = false;
        } else {
            static const unsigned link_offsets[] = {
                0x110, 0x108, 0x118, 0x100, 0x120, 0x90,  0x98,  0xa0,  0xa8,  0xb0,
                0xb8,  0xc0,  0xc8,  0xd0,  0xd8,  0xe0,  0xe8,  0xf0,  0xf8,  0x128,
                0x130, 0x138, 0x140, 0x148, 0x150, 0x158, 0x160, 0x168, 0x170, 0x178};
            for (unsigned link_offset : link_offsets)
                for (unsigned delta = 0; delta <= 0x200 && !player; delta += 8)
                    if (classifies_as_player(scene, link_offset, delta, false, &pawn)) {
                        discoveredLinkOffset = link_offset;
                        discoveredLinkDelta = delta;
                        discoveredLinkOffsetAtomic.store(link_offset, std::memory_order_release);
                        player = true;
                        break;
                    }
        }
        if (player || discoveredLinkOffset) {
            owner_class_remember(ownerClasses, ownerClassCount, ownerClassRotate, handle, player);
            if (player)
                ownerClassPlayerVersion.fetch_add(1, std::memory_order_release);
        }
    }
    return player;
}

// Player-attached particle models (e.g. hanging unsecured souls bag
// `holding_gold_neutral_model.vpcf` -> `soul_container.vmdl` and carried Soul
// Urn `idol_carry_model.vpcf` -> `idol_urn.vmdl`) render via C_OP_RenderModels
// -> CMDL -> CSceneAnimatableObject with `m_hOwner == kNoOwner` and
// `[scene_obj + discoveredLinkOffset] == cmdl + 8`. Once per engine frame
// during a Players-only capture, walk active player-attached particle effects
// and collect their verified CMDL CSceneObject* pointers.
struct ParticleModelOffsets {
    bool collResolved = false;
    std::uintptr_t collVtable = 0;
    std::uint32_t activeCountOff = 0;
    std::uint32_t cpCountOff = 0;
    std::uint32_t cpMaxOff = 0;
    std::uint32_t cpMapOff = 0;
    std::uint32_t cpArrayOff = 0;
    std::uint32_t cpStride = 0;
    std::uint32_t cpEntityOff = 0;
    std::uint32_t firstChildOff = 0;
    std::uint32_t nextSiblingOff = 0;
    bool renderModelsResolved = false;
    std::uintptr_t renderModelsVtable = 0;
    std::uint32_t modelAttrOff = 0;
    std::uint32_t attrTableOff = 0;
    bool cmdlResolved = false;
    bool cmdlCanPromote = false;
    std::uintptr_t cmdlVtable = 0;
    std::uint32_t cmdlSceneObjOff = 0;
    std::uint32_t cmdlAnimModeOff = 0;
    std::uint32_t cmdlDirtyOff = 0;
};
ParticleModelOffsets particleOffsets{};
std::mutex particleScenesMutex;
std::array<std::atomic<std::uintptr_t>, 256> particleScenes{};
std::atomic<unsigned> particleScenesCount{0};
std::atomic<std::uint32_t> particleScenesFrame{0};
std::atomic<unsigned> particleScenesPlayerGen{0};
std::atomic<unsigned> particleEffectsSeen{0};
std::atomic<unsigned> particleCollsVisited{0};
std::atomic<unsigned> particleRmsMatched{0};
std::atomic<unsigned> particleCmdlsSeen{0};
std::atomic<unsigned> particleCmdlPromoted{0};
std::atomic<unsigned> particleCmdlFail{0};
std::atomic<std::uint32_t> particleScene0Owner{0};
std::atomic<unsigned> particleScenesHits{0};
std::atomic<unsigned> particleCpPlayers{0};
std::atomic<unsigned> particleOwnerOnlyModels{0};

bool addr_in_range(std::uintptr_t addr, std::uintptr_t base, std::uintptr_t size) noexcept {
    return base != 0 && size != 0 && addr >= base && addr < base + size;
}
std::size_t find_bytes(const unsigned char* haystack, std::size_t hlen,
                       const unsigned char* needle, std::size_t nlen,
                       std::size_t start = 0) noexcept {
    if (!haystack || !needle || nlen == 0 || start + nlen > hlen)
        return hlen;
    for (std::size_t i = start; i + nlen <= hlen; ++i)
        if (std::memcmp(haystack + i, needle, nlen) == 0)
            return i;
    return hlen;
}
bool resolve_collection_offsets(std::uintptr_t coll_vt, std::uintptr_t pbase,
                                std::uintptr_t psize) noexcept {
    if (particleOffsets.collResolved && particleOffsets.collVtable == coll_vt)
        return true;
    if (!addr_in_range(coll_vt, pbase, psize))
        return false;
    const auto set_ent_fn = value<std::uintptr_t>(coll_vt + 0x90);
    const auto sim_fn = value<std::uintptr_t>(coll_vt + 0x108);
    const auto hier_fn = value<std::uintptr_t>(coll_vt + 0x408);
    if (!addr_in_range(set_ent_fn, pbase, psize) || !addr_in_range(sim_fn, pbase, psize) ||
        !addr_in_range(hier_fn, pbase, psize))
        return false;
    unsigned char set_ent[112]{};
    unsigned char sim[96]{};
    unsigned char hier[128]{};
    if (!read(set_ent_fn, set_ent) || !read(sim_fn, sim) || !read(hier_fn, hier))
        return false;
    // SetControlPointEntity (+0x90):
    //   cmp edi, [rcx + cpMaxOff]         (3b b9 <u32>)
    //   mov rax, [rcx + cpMapOff]         (48 8b 81 <u32>)
    //   imul rcx, rcx, cpStride           (48 69 c9 <u32>)
    //   add rcx, [rbx + cpArrayOff]       (48 03 8b <u32>)
    //   mov [rcx + cpEntityOff], r8       (4c 89 41 <u8>)
    const unsigned char pat_max[2]{0x3b, 0xb9};
    const unsigned char pat_map[3]{0x48, 0x8b, 0x81};
    const unsigned char pat_mul[3]{0x48, 0x69, 0xc9};
    const unsigned char pat_add[3]{0x48, 0x03, 0x8b};
    const unsigned char pat_ent[3]{0x4c, 0x89, 0x41};
    const std::size_t p_max = find_bytes(set_ent, sizeof(set_ent), pat_max, 2);
    const std::size_t p_map = find_bytes(set_ent, sizeof(set_ent), pat_map, 3, p_max);
    const std::size_t p_mul = find_bytes(set_ent, sizeof(set_ent), pat_mul, 3, p_map);
    const std::size_t p_add = find_bytes(set_ent, sizeof(set_ent), pat_add, 3, p_mul);
    const std::size_t p_ent = find_bytes(set_ent, sizeof(set_ent), pat_ent, 3, p_add);
    if (p_max + 6 > sizeof(set_ent) || p_map + 7 > sizeof(set_ent) ||
        p_mul + 7 > sizeof(set_ent) || p_add + 7 > sizeof(set_ent) ||
        p_ent + 4 > sizeof(set_ent))
        return false;
    std::uint32_t cp_max_off = 0, cp_map_off = 0, cp_stride = 0, cpa_off = 0;
    std::memcpy(&cp_max_off, set_ent + p_max + 2, 4);
    std::memcpy(&cp_map_off, set_ent + p_map + 3, 4);
    std::memcpy(&cp_stride, set_ent + p_mul + 3, 4);
    std::memcpy(&cpa_off, set_ent + p_add + 3, 4);
    const std::uint32_t cp_ent_off = set_ent[p_ent + 3];
    // Simulate (+0x108): activeCountOff and cpCountOff (cross-checks cpArrayOff + cpStride).
    const unsigned char pat_act[2]{0x83, 0x7b};
    const unsigned char pat_cpc[3]{0x44, 0x39, 0x8b};
    const unsigned char pat_cpa[3]{0x48, 0x8b, 0x83};
    const unsigned char pat_cps[3]{0x4d, 0x8d, 0x80};
    const std::size_t p_act = find_bytes(sim, sizeof(sim), pat_act, 2);
    const std::size_t p_cpc = find_bytes(sim, sizeof(sim), pat_cpc, 3);
    const std::size_t p_cpa = find_bytes(sim, sizeof(sim), pat_cpa, 3);
    const std::size_t p_cps = find_bytes(sim, sizeof(sim), pat_cps, 3);
    if (p_act + 4 > sizeof(sim) || sim[p_act + 3] != 0x00 || p_cpc + 7 > sizeof(sim) ||
        p_cpa + 7 > sizeof(sim) || p_cps + 7 > sizeof(sim) ||
        !(p_act < p_cpc && p_cpc < p_cpa && p_cpa < p_cps))
        return false;
    const std::uint32_t act_off = sim[p_act + 2];
    std::uint32_t cpc_off = 0, sim_cpa_off = 0, sim_stride = 0;
    std::memcpy(&cpc_off, sim + p_cpc + 3, 4);
    std::memcpy(&sim_cpa_off, sim + p_cpa + 3, 4);
    std::memcpy(&sim_stride, sim + p_cps + 3, 4);
    if (sim_cpa_off != cpa_off || sim_stride != cp_stride || act_off < 0x30 ||
        cpc_off < 0x100 || cpc_off > 0x400 || cp_max_off < 0x100 || cp_max_off > 0x400 ||
        cp_map_off < 0x100 || cp_map_off > 0x400 || cpa_off <= cpc_off || cpa_off > 0x400 ||
        cp_stride < 0x80 || cp_stride > 0x200 || cp_ent_off < 0x20 || cp_ent_off >= cp_stride)
        return false;
    const unsigned char pat_walk[3]{0x48, 0x8b, 0x5b};
    const std::size_t p_child = find_bytes(hier, sizeof(hier), pat_walk, 3, 0);
    if (p_child + 4 > sizeof(hier))
        return false;
    const std::size_t p_sib = find_bytes(hier, sizeof(hier), pat_walk, 3, p_child + 4);
    if (p_sib + 4 > sizeof(hier))
        return false;
    const std::uint32_t child_off = hier[p_child + 3];
    const std::uint32_t sib_off = hier[p_sib + 3];
    if (child_off < 0x10 || child_off > 0x80 || sib_off < 0x10 || sib_off > 0x80 ||
        child_off == sib_off)
        return false;
    particleOffsets.collVtable = coll_vt;
    particleOffsets.activeCountOff = act_off;
    particleOffsets.cpCountOff = cpc_off;
    particleOffsets.cpMaxOff = cp_max_off;
    particleOffsets.cpMapOff = cp_map_off;
    particleOffsets.cpArrayOff = cpa_off;
    particleOffsets.cpStride = cp_stride;
    particleOffsets.cpEntityOff = cp_ent_off;
    particleOffsets.firstChildOff = child_off;
    particleOffsets.nextSiblingOff = sib_off;
    particleOffsets.collResolved = true;
    return true;
}
bool resolve_render_models_offsets(std::uintptr_t renderer, std::uintptr_t pbase,
                                   std::uintptr_t psize) noexcept {
    const auto vt = value<std::uintptr_t>(renderer);
    if (!addr_in_range(vt, pbase, psize))
        return false;
    if (particleOffsets.renderModelsResolved)
        return vt == particleOffsets.renderModelsVtable;
    if (!class_name_contains(renderer, "C_OP_RenderModels"))
        return false;
    const auto slot30 = value<std::uintptr_t>(vt + 30 * 8);
    const auto slot49 = value<std::uintptr_t>(vt + 49 * 8);
    if (!addr_in_range(slot30, pbase, psize) || !addr_in_range(slot49, pbase, psize))
        return false;
    unsigned char b30[20]{};
    unsigned char b49[48]{};
    if (!read(slot30, b30) || !read(slot49, b49))
        return false;
    if (b30[0] != 0x8b || b30[1] != 0x89 || b30[6] != 0xb8 || b30[7] != 0x01 ||
        b30[8] != 0x00 || b30[9] != 0x00 || b30[10] != 0x00 || b30[11] != 0x48 ||
        b30[12] != 0xd3 || b30[13] != 0xe0)
        return false;
    std::uint32_t model_attr_off = 0;
    std::memcpy(&model_attr_off, b30 + 2, 4);
    if (model_attr_off < 0x100 || model_attr_off > 0x8000)
        return false;
    const unsigned char pat_attr[3]{0x48, 0x63, 0x81};
    const unsigned char pat_tbl[4]{0x48, 0x8b, 0xbc, 0xc2};
    const unsigned char pat_cnt[2]{0x39, 0x5a};
    const std::size_t p_attr = find_bytes(b49, sizeof(b49), pat_attr, 3);
    const std::size_t p_tbl = find_bytes(b49, sizeof(b49), pat_tbl, 4);
    const std::size_t p_cnt = find_bytes(b49, sizeof(b49), pat_cnt, 2);
    if (p_attr + 7 > sizeof(b49) || p_tbl + 8 > sizeof(b49) || p_cnt + 3 > sizeof(b49) ||
        !(p_attr < p_tbl && p_tbl < p_cnt))
        return false;
    std::uint32_t attr_off_check = 0, attr_table_off = 0;
    std::memcpy(&attr_off_check, b49 + p_attr + 3, 4);
    std::memcpy(&attr_table_off, b49 + p_tbl + 4, 4);
    if (attr_off_check != model_attr_off || b49[p_cnt + 2] != particleOffsets.activeCountOff ||
        attr_table_off < 0x100 || attr_table_off > 0x1000)
        return false;
    particleOffsets.renderModelsVtable = vt;
    particleOffsets.modelAttrOff = model_attr_off;
    particleOffsets.attrTableOff = attr_table_off;
    particleOffsets.renderModelsResolved = true;
    return true;
}
bool promote_cmdl_to_animatable(std::uintptr_t cmdl, std::uint32_t anim_off,
                                std::uint32_t dirty_off) noexcept {
    __try {
        auto* mode = reinterpret_cast<volatile std::int32_t*>(cmdl + anim_off);
        if (*mode != 0)
            return false;
        *mode = 1;
        MemoryBarrier();
        auto* dirty = reinterpret_cast<volatile std::uint16_t*>(cmdl + dirty_off);
        *dirty = 0x0101u;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool resolve_cmdl_scene_object(std::uintptr_t cmdl,
                               std::uintptr_t& out_scene) noexcept {
    if (cmdl < 0x10000 || (cmdl & 7)) {
        particleCmdlFail.fetch_or(1u, std::memory_order_relaxed);
        return false;
    }
    const auto vt = value<std::uintptr_t>(cmdl);
    if (vt < 0x10000) {
        particleCmdlFail.fetch_or(1u, std::memory_order_relaxed);
        return false;
    }
    if (!particleOffsets.cmdlResolved) {
        if (!class_name_contains(cmdl, "CMDL")) {
            particleCmdlFail.fetch_or(2u, std::memory_order_relaxed);
            return false;
        }
        const auto get_fn = value<std::uintptr_t>(vt + 0xb0);
        unsigned char body[8]{};
        if (get_fn < 0x10000 || !read(get_fn, body) || body[0] != 0x48 || body[1] != 0x8b ||
            body[2] != 0x81 || body[7] != 0xc3) {
            particleCmdlFail.fetch_or(4u, std::memory_order_relaxed);
            return false;
        }
        std::uint32_t off = 0;
        std::memcpy(&off, body + 3, 4);
        if (off < 0x40 || off > 0x200) {
            particleCmdlFail.fetch_or(4u, std::memory_order_relaxed);
            return false;
        }
        // Dynamically verify CMDL::SetAnimMode (slot 20 @ vt + 0xa0):
        //   cmp [rcx+animOff], edx; je +0xf; mov [rcx+animOff], edx;
        //   mov word ptr [rcx+dirtyOff], 0x0101; ret
        // Rigid particle models (mode 0, e.g. soul_container.vmdl) render via
        // CBaseSceneObjectDesc and bypass the CAnimatableSceneObjectDesc producer;
        // promoting mode 0 -> 1 lets CMDL::Update safely recreate them under
        // AnimatableSceneObjectDesc on the engine's own thread with no skeleton callback.
        particleOffsets.cmdlCanPromote = false;
        const auto mode_fn = value<std::uintptr_t>(vt + 0xa0);
        unsigned char body20[24]{};
        if (mode_fn >= 0x10000 && read(mode_fn, body20) && body20[0] == 0x39 &&
            body20[1] == 0x91 && body20[6] == 0x74 && body20[8] == 0x89 && body20[9] == 0x91 &&
            body20[14] == 0x66 && body20[15] == 0xc7 && body20[16] == 0x81 &&
            body20[21] == 0x01 && body20[22] == 0x01 && body20[23] == 0xc3) {
            std::uint32_t anim_off = 0, anim_off2 = 0, dirty_off = 0;
            std::memcpy(&anim_off, body20 + 2, 4);
            std::memcpy(&anim_off2, body20 + 10, 4);
            std::memcpy(&dirty_off, body20 + 17, 4);
            if (anim_off == anim_off2 && anim_off >= 0x80 && anim_off <= 0x280 &&
                dirty_off >= 0x80 && dirty_off <= 0x280 && dirty_off != anim_off) {
                particleOffsets.cmdlAnimModeOff = anim_off;
                particleOffsets.cmdlDirtyOff = dirty_off;
                particleOffsets.cmdlCanPromote = true;
            }
        }
        particleOffsets.cmdlVtable = vt;
        particleOffsets.cmdlSceneObjOff = off;
        particleOffsets.cmdlResolved = true;
    } else if (vt != particleOffsets.cmdlVtable) {
        particleCmdlFail.fetch_or(2u, std::memory_order_relaxed);
        return false;
    }
    if (particleOffsets.cmdlCanPromote &&
        value<std::int32_t>(cmdl + particleOffsets.cmdlAnimModeOff) == 0) {
        if (promote_cmdl_to_animatable(cmdl, particleOffsets.cmdlAnimModeOff,
                                       particleOffsets.cmdlDirtyOff))
            particleCmdlPromoted.fetch_add(1, std::memory_order_relaxed);
    }
    const auto scene_obj = value<std::uintptr_t>(cmdl + particleOffsets.cmdlSceneObjOff);
    if (scene_obj < 0x10000 || (scene_obj & 7)) {
        particleCmdlFail.fetch_or(8u, std::memory_order_relaxed);
        return false;
    }
    out_scene = scene_obj;
    return true;
}
void refresh_player_particle_scenes_locked(std::uint32_t engineFrame) noexcept {
    unsigned count = 0;
    const unsigned player_gen = ownerClassPlayerVersion.load(std::memory_order_acquire);
    const auto snapshot_fn = particleSnapshotFn.load(std::memory_order_acquire);
    const auto handle_resolver = entityHandleResolverFn.load(std::memory_order_acquire);
    if (!snapshot_fn || !ownerFieldOffset || !sceneNodeFieldOffset) {
        particleScenesCount.store(0, std::memory_order_release);
        particleScenesPlayerGen.store(player_gen, std::memory_order_release);
        particleScenesFrame.store(engineFrame, std::memory_order_release);
        return;
    }
    ActiveParticleEffect effects[512]{};
    std::uintptr_t pbase = 0, psize = 0;
    const std::size_t n = snapshot_fn(effects, 512, &pbase, &psize);
    particleEffectsSeen.store(static_cast<unsigned>(n), std::memory_order_relaxed);
    const std::uint32_t stage = stageHidden.load(std::memory_order_relaxed);
    std::uintptr_t hidden_pawn = 0;
    std::array<std::uint32_t, 256> knownPlayers{};
    unsigned knownPlayerCount = 0;
    {
        std::lock_guard<std::mutex> ownerLock(ownerClassMutex);
        hidden_pawn = stage ? stageHiddenPawnEntity : 0;
        for (unsigned k = 0; k < ownerClassCount && knownPlayerCount < knownPlayers.size(); ++k)
            if (ownerClasses[k].player && ownerClasses[k].handle != 0 &&
                ownerClasses[k].handle != scene_sandbox::kNoOwner)
                knownPlayers[knownPlayerCount++] = ownerClasses[k].handle;
    }
    auto value_is_player = [&](std::uintptr_t val) noexcept -> bool {
        if (val == 0 || val == scene_sandbox::kNoOwner)
            return false;
        if ((val >> 32) == 0) {
            const auto handle = static_cast<std::uint32_t>(val);
            if (stage && handle == stage)
                return false;
            for (unsigned k = 0; k < knownPlayerCount; ++k)
                if (knownPlayers[k] == handle)
                    return true;
            if (!handle_resolver)
                return false;
            const std::uintptr_t ent = handle_resolver(handle);
            if (ent < 0x10000)
                return false;
            std::uintptr_t pawn = 0;
            if (!entity_is_player(ent, &pawn))
                return false;
            if (stage && hidden_pawn && pawn == hidden_pawn)
                return false;
            return true;
        }
        std::uintptr_t pawn = 0;
        if (!entity_is_player(val, &pawn))
            return false;
        if (stage && hidden_pawn && pawn == hidden_pawn)
            return false;
        return true;
    };
    for (std::size_t i = 0; i < n && count < particleScenes.size(); ++i) {
        const std::uintptr_t effect = effects[i].effect;
        const std::uintptr_t root = effects[i].collection;
        if (effect < 0x10000 || root < 0x10000)
            continue;
        const auto root_vt = value<std::uintptr_t>(root);
        if (!resolve_collection_offsets(root_vt, pbase, psize))
            continue;
        bool attached_to_player = false;
        const auto cp_count = value<std::int32_t>(root + particleOffsets.cpCountOff);
        const auto cp_max = value<std::int32_t>(root + particleOffsets.cpMaxOff);
        const auto cp_map = value<std::uintptr_t>(root + particleOffsets.cpMapOff);
        const auto cp_array = value<std::uintptr_t>(root + particleOffsets.cpArrayOff);
        if (cp_count >= 1 && cp_count <= 128 && cp_max >= 0 && cp_map >= 0x10000 &&
            cp_array >= 0x10000) {
            const auto slot = value<std::uint8_t>(cp_map);
            if (slot != 0xffu && static_cast<std::int32_t>(slot) < cp_count) {
                const auto cp0_info =
                    cp_array + static_cast<std::uintptr_t>(slot) * particleOffsets.cpStride;
                const auto cp0_ent = value<std::uintptr_t>(cp0_info + particleOffsets.cpEntityOff);
                if (value_is_player(cp0_ent))
                    attached_to_player = true;
            }
        }
        if (!attached_to_player) {
            const auto eff_owner = value<std::uintptr_t>(effect + 0x50);
            if (value_is_player(eff_owner))
                particleOwnerOnlyModels.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        particleCpPlayers.fetch_add(1, std::memory_order_relaxed);
        std::uintptr_t stack[64]{};
        unsigned sp = 0, visited = 0;
        stack[sp++] = root;
        while (sp > 0 && visited < 64 && count < particleScenes.size()) {
            const std::uintptr_t coll = stack[--sp];
            ++visited;
            if (coll < 0x10000 || value<std::uintptr_t>(coll) != root_vt)
                continue;
            particleCollsVisited.fetch_add(1, std::memory_order_relaxed);
            const auto first_child = value<std::uintptr_t>(coll + particleOffsets.firstChildOff);
            for (std::uintptr_t ch = first_child, sib_lim = 0;
                 ch >= 0x10000 && sib_lim < 32 && sp < 64; ++sib_lim) {
                if (value<std::uintptr_t>(ch) != root_vt)
                    break;
                stack[sp++] = ch;
                const auto next_ch = value<std::uintptr_t>(ch + particleOffsets.nextSiblingOff);
                if (next_ch == ch)
                    break;
                ch = next_ch;
            }
            const auto active = value<std::int32_t>(coll + particleOffsets.activeCountOff);
            if (active <= 0 || active > 256)
                continue;
            const auto def_handle = value<std::uintptr_t>(coll + 0x18);
            const auto def = def_handle >= 0x10000 ? value<std::uintptr_t>(def_handle) : 0;
            if (def < 0x10000)
                continue;
            // CParticleSystemDefinition::m_Renderers (CUtlVector<CParticleFunctionRenderer*>):
            // count at +0xa0, data pointer at +0xa8 (verified in CParticleCollection::Render).
            const auto rcount = value<std::int32_t>(def + 0xa0);
            const auto rarr = value<std::uintptr_t>(def + 0xa8);
            if (rcount <= 0 || rcount > 64 || rarr < 0x10000)
                continue;
            for (std::int32_t r = 0; r < rcount && count < particleScenes.size(); ++r) {
                const auto renderer = value<std::uintptr_t>(rarr + std::size_t(r) * 8);
                if (renderer < 0x10000 || !resolve_render_models_offsets(renderer, pbase, psize))
                    continue;
                particleRmsMatched.fetch_add(1, std::memory_order_relaxed);
                const auto attr = value<std::int32_t>(renderer + particleOffsets.modelAttrOff);
                if (attr < 0 || attr >= 64)
                    continue;
                const auto arr = value<std::uintptr_t>(coll + particleOffsets.attrTableOff +
                                                       std::size_t(attr) * 8);
                if (arr < 0x10000)
                    continue;
                for (std::int32_t p = 0; p < active && count < particleScenes.size(); ++p) {
                    const auto cmdl = value<std::uintptr_t>(arr + std::size_t(p) * 8);
                    if (cmdl >= 0x10000)
                        particleCmdlsSeen.fetch_add(1, std::memory_order_relaxed);
                    std::uintptr_t scene_obj = 0;
                    if (!resolve_cmdl_scene_object(cmdl, scene_obj))
                        continue;
                    bool dup = false;
                    for (unsigned k = 0; k < count; ++k)
                        if (particleScenes[k].load(std::memory_order_relaxed) == scene_obj) {
                            dup = true;
                            break;
                        }
                    if (!dup) {
                        if (count == 0 && sceneLayout.owner)
                            particleScene0Owner.store(
                                value<std::uint32_t>(scene_obj + sceneLayout.owner),
                                std::memory_order_relaxed);
                        particleScenes[count++].store(scene_obj, std::memory_order_relaxed);
                    }
                }
            }
        }
    }
    particleScenesCount.store(count, std::memory_order_release);
    particleScenesPlayerGen.store(player_gen, std::memory_order_release);
    particleScenesFrame.store(engineFrame, std::memory_order_release);
}
void warm_player_particle_scenes(std::uint32_t engineFrame) noexcept {
    if (!playersOnly)
        return;
    const unsigned cur_gen = ownerClassPlayerVersion.load(std::memory_order_acquire);
    if (particleScenesFrame.load(std::memory_order_acquire) != engineFrame ||
        particleScenesPlayerGen.load(std::memory_order_acquire) != cur_gen) {
        std::lock_guard<std::mutex> lock(particleScenesMutex);
        if (particleScenesFrame.load(std::memory_order_relaxed) != engineFrame ||
            particleScenesPlayerGen.load(std::memory_order_relaxed) != cur_gen)
            refresh_player_particle_scenes_locked(engineFrame);
    }
}
bool particle_scene_is_player(std::uintptr_t scene_obj, std::uint32_t engineFrame) noexcept {
    if (scene_obj < 0x10000 || !playersOnly)
        return false;
    warm_player_particle_scenes(engineFrame);
    const unsigned live = particleScenesCount.load(std::memory_order_acquire);
    for (unsigned i = 0; i < live; ++i)
        if (particleScenes[i].load(std::memory_order_relaxed) == scene_obj) {
            particleScenesHits.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    return false;
}
ProducerTable<4096> producers;
SubmittedOwners<512, Microsoft::WRL::ComPtr<ID3D11Buffer>> submittedOwners;
void producer_store(std::uint64_t frame, std::uint64_t instance, std::uint64_t records,
                    std::uint32_t owner, const std::uint32_t* record,
                    std::uint64_t event) noexcept {
    ProducerEntry entry{frame, instance, records, event, owner, {}};
    std::copy(record, record + 8, entry.record);
    producers.store(entry);
}
std::optional<ProducerEntry> producer_lookup(std::uint64_t frame, std::uint64_t instance,
                                             std::uint64_t records) noexcept {
    return producers.lookup(frame, instance, records);
}
void producer_probe(std::uint64_t frame, const Event* e) noexcept {

    if (producerProbeCount >= 8)
        return;
    ++producerProbeCount;
    const auto producerSnapshot = producers.snapshot();
    const auto& producerTable = producerSnapshot.entries;
    const auto producerTableCount = producerSnapshot.count;
    try {
        std::ofstream f(directory + L"dolly_owner_producers.txt",
                        producerProbeCount > 1 ? (std::ios::out | std::ios::app)
                                               : (std::ios::out | std::ios::trunc));
        if (!f)
            return;
        unsigned sameFrame = 0;
        for (unsigned i = 0; i < producerTableCount; ++i)
            if (producerTable[i].frame == frame)
                ++sameFrame;
        f << "lookup frame " << frame << " records " << e->w[25] << " entries "
          << producerTableCount << " sameFrame " << sameFrame << " slots";
        for (unsigned candidate = 0; candidate < 32; ++candidate) {
            if (!(e->w[45] & (1ULL << candidate)))
                continue;
            const auto packed = e->w[49 + candidate * 2];
            const auto off = static_cast<std::uint64_t>(packed >> 32) + e->w[116] + e->w[11] * 4;
            if ((packed & 0xffffffff) != 4 || off > 0xffffffff || off % 4) {
                f << " s" << candidate << ":bad";
                continue;
            }
            const auto idx = static_cast<std::uint64_t>(off / 4);
            std::uint64_t nearDelta = ~std::uint64_t(0), nearFrame = 0;
            for (unsigned i = 0; i < producerTableCount; ++i)
                if (producerTable[i].instance == idx) {
                    const auto d = producerTable[i].frame > frame ? producerTable[i].frame - frame
                                                                  : frame - producerTable[i].frame;
                    if (d < nearDelta) {
                        nearDelta = d;
                        nearFrame = producerTable[i].frame;
                    }
                }
            f << " s" << candidate << ":inst " << idx << " hit "
              << (producer_lookup(frame, idx, e->w[25]) ? 1 : 0) << " near "
              << (nearDelta == ~std::uint64_t(0)
                      ? "-"
                      : std::to_string(nearFrame) + "/" + std::to_string(nearDelta))
                     .c_str();
        }
        f << "\n frame-instances:";
        for (unsigned i = 0; i < producerTableCount && i < 8; ++i)
            if (producerTable[i].frame == frame)
                f << " " << producerTable[i].instance;
        f << "\n";
        f.flush();
    } catch (...) {
    }
}
std::uint64_t stamp() noexcept {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
std::uint32_t frame() noexcept {
    return sceneBase ? value<std::uint32_t>(sceneBase + sceneLayout.frame) : 0;
}
std::uintptr_t cpu(std::uintptr_t global) noexcept {
    return sceneBase ? value<std::uintptr_t>(value<std::uintptr_t>(sceneBase + global) + 0x18) : 0;
}
std::uintptr_t buffer(std::uintptr_t global) noexcept {
    return sceneBase ? value<std::uintptr_t>(value<std::uintptr_t>(sceneBase + global) +
                                             sceneLayout.gpu_buffer)
                     : 0;
}
bool scene_instance_record(unsigned index, std::uint32_t (&record)[8]) noexcept {
    if (!sceneBase)
        return false;
    const auto stack = value<std::uintptr_t>(sceneBase + sceneLayout.stack);
    const auto base = value<std::uintptr_t>(stack + 0x18);
    const auto end = value<std::uintptr_t>(stack + 8);
    if (!stack || !base || end < base)
        return false;
    const auto address = base + static_cast<std::uint64_t>(index) * 32;
    return address >= base && address <= end && end - address >= sizeof(record) &&
           read(address, record);
}
// Remember the owner of one produced instance for the draw hook. Stage hiding
// also fingerprints the record the producer just wrote in that slot.
void remember_hide_owner(int result, std::uint32_t owner, std::uint32_t engineFrame) noexcept {
    if (result < 0 || static_cast<unsigned>(result) >= HideSlots)
        return;
    std::uint64_t fingerprint = 0;
    if (stageHidden.load(std::memory_order_relaxed) || owner == kHiddenMapPieceOwner) {
        std::uint32_t record[8]{};
        if (scene_instance_record(static_cast<unsigned>(result), record))
            fingerprint = hide_record_fingerprint(record);
    }
    hideRecords[result].store(fingerprint, std::memory_order_relaxed);
    hideOwners[result].store((std::uint64_t(engineFrame) << 32) | owner,
                             std::memory_order_release);
}
void remember_crypto_slot(int result, std::uintptr_t scene_obj, std::uint32_t owner,
                          std::uint32_t engineFrame) noexcept {
    if (result < 0 || static_cast<unsigned>(result) >= HideSlots)
        return;
    std::uint64_t fingerprint = 0;
    std::uint32_t record[8]{};
    if (scene_instance_record(static_cast<unsigned>(result), record))
        fingerprint = hide_record_fingerprint(record);
    auto& slot = cryptoSlots[static_cast<unsigned>(result)];
    slot.scene_obj.store(scene_obj, std::memory_order_relaxed);
    slot.fingerprint.store(fingerprint, std::memory_order_relaxed);
    slot.frame_owner.store((std::uint64_t(engineFrame) << 32) | owner, std::memory_order_release);
}
struct Write {
    Event* event = nullptr;
    bool admitted = false;
    explicit Write(unsigned kind, bool completion_seal = false) noexcept {
        if (!armed.load(std::memory_order_acquire) || !events.ensure())
            return;
        if (!captureOwnership.enter_event(kind, completion_seal))
            return;
        admitted = true;
        unsigned index = 0;
        if (sequenceV3) {
            const auto allocated = eventSlots.acquire();
            if (!allocated) {
                dropped.fetch_add(1);
                sequenceStall = true;
                return;
            }
            index = *allocated;
            auto high = used.load();
            while (high < index + 1 && !used.compare_exchange_weak(high, index + 1)) {
            }
            events[index] = Event{};
            completed[index].store(false, std::memory_order_relaxed);
        } else {
            index = used.fetch_add(1, std::memory_order_relaxed);
        }
        if (index >= Capacity) {
            dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        event = &events[index];
        event->w[0] = kind;
        event->w[1] = GetCurrentThreadId();
        event->w[2] = stamp();
        event->w[4] = frame();
    }
    ~Write() {
        if (event && events) {
            event->w[5] = frame();
            event->w[3] = stamp();
            completed[event - events.get()].store(true, std::memory_order_release);
            if (sequenceV3)
                eventSlots.release(static_cast<unsigned>(event - events.get()));
        }
        if (admitted)
            captureOwnership.leave_event();
    }
};
int hook_common(std::uintptr_t a, void* object, void* mesh, void* opaque, void* params,
                std::uint32_t mode, unsigned char* flag, std::uint32_t* outA, std::uint32_t* outB,
                std::uint32_t* outC) {
    const auto obj = reinterpret_cast<std::uintptr_t>(object);
    ++producerCalls;
    const auto observedOwner = value<std::uint32_t>(obj + sceneLayout.owner);
    const auto observedFrame = frame();
    if (auto observer = poseObserver.load(std::memory_order_acquire))
        observer(observedOwner, observedFrame);
    if (auto observer = sceneWorldObserver.load(std::memory_order_acquire))
        observer(value<void*>(obj + 0xD0));
    dolly::map_edit_runtime::observe_scene_object(object, observedOwner, observedFrame);
    const bool mapPieceHidden = dolly::map_edit_runtime::is_object_hidden(object);
    if (mapPieceHidden) {
        mapPieceHideFrame.store(observedFrame, std::memory_order_release);
        mapPieceHideSeen.store(true, std::memory_order_release);
        if (!wantDrawHooks.load(std::memory_order_relaxed)) {
            wantDrawHooks.store(true, std::memory_order_release);
            if (hashesOk)
                layoutRequested.store(true, std::memory_order_release);
        }
    } else if (mapPieceHideSeen.load(std::memory_order_relaxed)) {
        const std::uint32_t lastHide = mapPieceHideFrame.load(std::memory_order_relaxed);
        if (std::int32_t(observedFrame - lastHide) > 2)
            mapPieceHideSeen.store(false, std::memory_order_release);
    }
    // Hiding runs without a capture: remember the owner for each produced
    // instance so the draw hook can skip exactly that handle. No events, no
    // allocation, no GPU work.
    if (producerCapture.hides(hidingActive.load(std::memory_order_acquire),
                              captureActive.load(std::memory_order_acquire))) {
        const int result = forward_producer(original, originalSeptember, a, object, mesh, opaque,
                                            params, mode, flag, outA, outB, outC);
        const auto rawOwnerH = value<std::uint32_t>(obj + sceneLayout.owner);
        const auto efH = frame();
        remember_hide_owner(result, mapPieceHidden ? kHiddenMapPieceOwner : rawOwnerH, efH);
        if (gCryptoArmed.load(std::memory_order_relaxed) ||
            gHeroMatteArmed.load(std::memory_order_relaxed))
            remember_crypto_slot(result, obj, rawOwnerH, efH);
        return result;
    }
    if (!producerCapture.records(captureActive.load(std::memory_order_acquire),
                                 armed.load(std::memory_order_acquire))) {
        const int result = forward_producer(original, originalSeptember, a, object, mesh, opaque,
                                            params, mode, flag, outA, outB, outC);
        const auto ef = frame();
        if (mapPieceHidden) {
            remember_hide_owner(result, kHiddenMapPieceOwner, ef);
        } else if (mapPieceHideSeen.load(std::memory_order_relaxed) && result >= 0 &&
                   static_cast<unsigned>(result) < HideSlots) {
            hideOwners[result].store(0, std::memory_order_release);
        }
        if (gCryptoArmed.load(std::memory_order_relaxed) ||
            gHeroMatteArmed.load(std::memory_order_relaxed))
            remember_crypto_slot(result, obj, value<std::uint32_t>(obj + sceneLayout.owner), ef);
        return result;
    }
    const auto rawOwner = value<std::uint32_t>(obj + sceneLayout.owner);
    std::uint32_t effectiveOwner = rawOwner;
    if (captureActive.load(std::memory_order_acquire)) {
        const auto engineFrame = frame();
        const bool stage_hiding = stageHidden.load(std::memory_order_relaxed) != 0;
        bool isPlayer = false;
        if (rawOwner != 0 && rawOwner != scene_sandbox::kNoOwner)
            isPlayer = owner_is_player(rawOwner, obj);
        if (!isPlayer && playersOnly && !npcsOnly && particle_scene_is_player(obj, engineFrame)) {
            isPlayer = true;
            effectiveOwner = kPlayerParticleOwner;
        }
        if (!isPlayer) {
            const int result = forward_producer(original, originalSeptember, a, object, mesh,
                                                opaque, params, mode, flag, outA, outB, outC);
            if (stage_hiding || mapPieceHidden)
                remember_hide_owner(result, mapPieceHidden ? kHiddenMapPieceOwner : rawOwner,
                                    engineFrame);
            if (result >= 0 && static_cast<unsigned>(result) <
                                   value<std::uint32_t>(sceneBase + sceneLayout.capacity)) {
                const std::uint32_t empty[8]{};
                producer_store(engineFrame, static_cast<unsigned>(result),
                               buffer(sceneLayout.records), 0, empty, 0);
            }
            return result;
        }
    }
    if (sequenceV2) {
        // Shot-aligned captures only ever record during the authored take;
        // preparation frames would otherwise fill the bounded event buffer
        // before the first frame can be sealed.
        if (sequenceV3 && authoredReplayTime.load(std::memory_order_acquire) < 0.0) {
            const int preResult = forward_producer(original, originalSeptember, a, object, mesh,
                                                   opaque, params, mode, flag, outA, outB, outC);
            if (stageHidden.load(std::memory_order_relaxed) != 0 || mapPieceHidden)
                remember_hide_owner(preResult, mapPieceHidden ? kHiddenMapPieceOwner : rawOwner,
                                    frame());
            return preResult;
        }
        ++producerKnownCalls;
    }
    if (sequenceV2) {
        // Shot-aligned captures pair draws through the producer table and
        // never consume the bounded event ring: a players-only take would
        // otherwise fill it long before the last frame is sealed.
        const auto engineFrame = frame();
        const int sequenceResult = forward_producer(original, originalSeptember, a, object, mesh,
                                                    opaque, params, mode, flag, outA, outB, outC);
        if (stageHidden.load(std::memory_order_relaxed) != 0 || mapPieceHidden)
            remember_hide_owner(sequenceResult, mapPieceHidden ? kHiddenMapPieceOwner : rawOwner,
                                engineFrame);
        const auto stack = value<std::uintptr_t>(sceneBase + sceneLayout.stack);
        const auto base = value<std::uintptr_t>(stack + 0x18);
        const auto end = value<std::uintptr_t>(stack + 8);
        const auto capacity = value<std::uint32_t>(sceneBase + sceneLayout.capacity);
        const auto recordsBuffer = buffer(sceneLayout.records);
        if (sequenceResult >= 0 && static_cast<unsigned>(sequenceResult) < capacity && base &&
            end >= base) {
            const auto address = base + static_cast<std::uint64_t>(sequenceResult) * 32;
            std::uint32_t sequenceRecord[8]{};
            if (address >= base && address <= end && end - address >= sizeof(sequenceRecord) &&
                read(address, sequenceRecord))
                producer_store(
                    engineFrame,
                    static_cast<std::uint64_t>(static_cast<std::uint32_t>(sequenceResult)),
                    recordsBuffer, effectiveOwner, sequenceRecord, 0);
        }
        return sequenceResult;
    }
    Write write(1);
    auto* e = write.event;
    const auto m = reinterpret_cast<std::uintptr_t>(mesh);
    if (e) {
        e->w[6] = obj;
        e->w[7] = m;
        e->w[8] = value<std::uint32_t>(obj + sceneLayout.owner);
        e->w[9] = value<std::uintptr_t>(obj);
        e->w[34] = value<std::uint64_t>(septemberScene ? m + 0x40
                                                       : value<std::uintptr_t>(m + 0x48) + 0x10);
        e->w[35] = mode;
    }
    const int result = forward_producer(original, originalSeptember, a, object, mesh, opaque,
                                        params, mode, flag, outA, outB, outC);
    const auto engineFrame = frame();
    if (mapPieceHidden)
        remember_hide_owner(result, kHiddenMapPieceOwner, engineFrame);
    const auto ownerHandle = value<std::uint32_t>(obj + sceneLayout.owner);
    const auto stack = value<std::uintptr_t>(sceneBase + sceneLayout.stack);
    const auto base = value<std::uintptr_t>(stack + 0x18);
    const auto end = value<std::uintptr_t>(stack + 8);
    const auto capacity = value<std::uint32_t>(sceneBase + sceneLayout.capacity);
    const auto recordsBuffer = buffer(sceneLayout.records);
    std::uint32_t record[8]{};
    bool recordOk = false;
    if (result >= 0 && static_cast<unsigned>(result) < capacity && base && end >= base) {
        const auto address = base + static_cast<std::uint64_t>(result) * 32;
        recordOk = address >= base && address <= end && end - address >= sizeof(record) &&
                   read(address, record);
    }
    if (e) {
        e->w[10] = static_cast<std::uint32_t>(result);
        e->w[11] = base;
        e->w[22] = cpu(sceneLayout.cpu_transforms);
        e->w[23] = buffer(sceneLayout.transforms);
        e->w[24] = recordsBuffer;
        e->w[25] = buffer(sceneLayout.ids);
        const auto cache = septemberScene ? 0 : value<std::uintptr_t>(m + 0x48);
        e->w[26] = (cache ? value<std::uint32_t>(cache + 0x20) : 0);
        e->w[27] = (cache ? value<std::uint32_t>(cache + 0x28) : 0);
        e->w[28] = (cache ? value<std::uint32_t>(cache + 0x24) : 0);
        e->w[29] = ownerHandle;
        if (recordOk) {
            for (unsigned i = 0; i < 8; ++i)
                e->w[14 + i] = record[i];
            e->w[12] = record[1];
            e->w[13] = 1;
        }
        e->w[30] = cpu(sceneLayout.stack);
        e->w[31] = buffer(sceneLayout.transforms);
        e->w[32] = recordsBuffer;
        e->w[33] = value<std::uint64_t>(septemberScene ? m + 0x40 : cache + 0x10);
        e->w[36] = sceneBase;
    }
    if (recordOk)
        producer_store(engineFrame, static_cast<std::uint64_t>(static_cast<std::uint32_t>(result)),
                       recordsBuffer, ownerHandle, record,
                       (e && events) ? static_cast<std::uint64_t>(e - events.get()) + 1 : 0);
    return result;
}
int __fastcall hook(std::uintptr_t a, void* object, void* mesh, void* opaque, void* params,
                    std::uint32_t mode, unsigned char* flag, std::uint32_t* outA,
                    std::uint32_t* outB) {
    return hook_common(a, object, mesh, opaque, params, mode, flag, outA, outB, nullptr);
}
int __fastcall hook_september(std::uintptr_t a, void* object, void* mesh, void* opaque,
                              void* params, std::uint32_t mode, unsigned char* flag,
                              std::uint32_t* outA, std::uint32_t* outB, std::uint32_t* outC) {
    return hook_common(a, object, mesh, opaque, params, mode, flag, outA, outB, outC);
}
bool install(void* target) noexcept {
    if (!hashesOk || !sceneBase ||
        value<std::uintptr_t>(sceneBase + sceneLayout.object) != sceneBase + sceneLayout.table)
        return false;
    unsigned char bytes[32]{};
    if (!sceneProfile || !read(reinterpret_cast<std::uintptr_t>(target), bytes) ||
        std::memcmp(bytes, sceneProfile->prologue, sizeof(bytes)))
        return false;
    const auto init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    if (MH_CreateHook(target,
                      septemberScene ? reinterpret_cast<void*>(&hook_september)
                                     : reinterpret_cast<void*>(&hook),
                      septemberScene ? reinterpret_cast<void**>(&originalSeptember)
                                     : reinterpret_cast<void**>(&original)) != MH_OK)
        return false;
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        return false;
    }
    return true;
}
void status(const char* text) noexcept {
    try {
        const auto path = directory + L"dolly_owner_status.txt";
        const auto tmp = path + L".tmp";
        std::ofstream f(tmp, std::ios::trunc);
        f << text << '\n';
        if (!captureRequest.empty())
            f << "request " << captureRequest << '\n';
        if (sequenceV4 && !scratchHex.empty()) f << "scratch " << scratchHex << '\n';
        f.close();
        if (f)
            MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (scratchReady) {
            const auto retainedPath = captureDirectory + L"capture-status.txt";
            const auto retainedTmp = retainedPath + L".tmp";
            std::ofstream retained(retainedTmp, std::ios::trunc);
            retained << text << '\n' << "request " << captureRequest << '\n';
            retained.close();
            if (retained)
                MoveFileExW(retainedTmp.c_str(), retainedPath.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    } catch (...) {
    }
}
bool dump_frame_meta() noexcept {
    if (!captureOwnership.closed())
        return false;
    if (!sequenceV2 || framesSealed == 0)
        return true;
    try {
        std::ofstream m(captureDirectory + L"dolly_owner_frame_meta.bin",
                        std::ios::binary | std::ios::trunc);
        const std::uint64_t header[8] = {
            0x314154454d564f44ULL, 1, 64, framesSealed, 0, 0, 0, 0};
        m.write(reinterpret_cast<const char*>(header), sizeof(header));
        for (unsigned i = 0; i < framesSealed; ++i) {
            std::uint64_t replay = 0;
            std::memcpy(&replay, &frameMeta[i].replay_time, 8);
            const std::uint64_t record[8] = {i,
                                             replay,
                                             frameMeta[i].epoch,
                                             frameMeta[i].draws,
                                             frameMeta[i].first,
                                             frameMeta[i].last,
                                             frameMeta[i].wall_ms,
                                             frameMeta[i].delta_ms};
            m.write(reinterpret_cast<const char*>(record), sizeof(record));
        }
        m.flush();
        return bool(m);
    } catch (...) {
        return false;
    }
}
bool dump(const wchar_t* path) noexcept {
    if (!captureOwnership.closed())
        return false;
    try {
        const std::uint64_t dumpCount =
            events ? capture_event_dump_count(used.load(), Capacity, sequenceV2) : 0ULL;
        const std::uint64_t header[8] = {0x31564f52504c4c44ULL,
                                         sequenceV3 ? 14ULL : 13ULL,
                                         sizeof(Event),
                                         dumpCount,
                                         dropped.load(),
                                         startFrame,
                                         frame(),
                                         sceneBase};
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(header), sizeof(header));
        if (events && dumpCount > 0)
            f.write(reinterpret_cast<const char*>(events.get()), dumpCount * sizeof(Event));
        f.flush();
        auto saveMatte = [](std::ofstream& m, const MatteSlot& slot) {
            const auto& matte = slot.capture;
            const std::uint32_t header[4] = {matte.width, matte.height,
                                             static_cast<std::uint32_t>(slot.draw),
                                             static_cast<std::uint32_t>(slot.event)};
            m.write(reinterpret_cast<const char*>(header), sizeof(header));
            m.write(reinterpret_cast<const char*>(matte.pixels.data()), matte.pixels.size());
        };
        if (aggregateMode && !sequenceV2) {
            std::ofstream m(directory + L"dolly_owner_color_frame.bin",
                            std::ios::binary | std::ios::trunc);
            for (unsigned i = 0; i < (sequenceMode ? 2u : 1u); ++i) {
                const auto& slot = colorFrames[i];
                const auto& capture = slot.capture;
                if (!capture.complete)
                    continue;
                const std::uint64_t header[8] = {0x314641524c4f4344ULL,
                                                 capture.width,
                                                 capture.height,
                                                 slot.draws,
                                                 slot.first,
                                                 slot.last,
                                                 slot.epoch,
                                                 8};
                m.write(reinterpret_cast<const char*>(header), sizeof(header));
                m.write(reinterpret_cast<const char*>(capture.pixels.data()),
                        capture.pixels.size());
            }
            m.flush();
            if (!m)
                return false;
        }
        if (meshMode && !aggregateMode) {
            unsigned count = 0;
            for (const auto& slot : mattes)
                if (slot.capture.complete)
                    ++count;
            std::ofstream m(directory +
                                (colorMode ? L"dolly_owner_colors.bin" : L"dolly_owner_mattes.bin"),
                            std::ios::binary | std::ios::trunc);
            const std::uint32_t header[2] = {colorMode ? 0x31434f44u : 0x314d4f44u, count};
            m.write(reinterpret_cast<const char*>(header), sizeof(header));
            for (const auto& slot : mattes)
                if (slot.capture.complete)
                    saveMatte(m, slot);
            m.flush();
            if (!m)
                return false;
        } else if (mattes[0].capture.complete) {
            std::ofstream m(directory + L"dolly_owner_matte.rgba",
                            std::ios::binary | std::ios::trunc);
            saveMatte(m, mattes[0]);
            m.flush();
            if (!m)
                return false;
        }
        return bool(f);
    } catch (...) {
        return false;
    }
}
}
void publish_replay_time(double seconds, bool completed) noexcept {
    seconds = capture_path_phase(seconds, completed);
    ++publishCalls;
    if (seconds >= 0.0) {
        ++publishValid;
        lastAuthored = seconds;
        lastAuthoredTick = GetTickCount64();
        if (seconds > maxAuthored) {
            maxAuthored = seconds;
            lastAdvancedTick = lastAuthoredTick;
        }
    }
    authoredReplayTime.store(seconds, std::memory_order_release);
}
double current_replay_time() noexcept {
    return authoredReplayTime.load(std::memory_order_acquire);
}
namespace {
std::atomic<unsigned> uploadUpdates{0};
}
void mapped_upload(ID3D11DeviceContext* context, ID3D11Resource* resource, unsigned sub,
                   unsigned map_type, void* data) noexcept {
    if (!captureActive.load(std::memory_order_acquire) || !context || !resource || !data || sub ||
        map_type == D3D11_MAP_READ)
        return;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mappedBuffer;
    if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(&mappedBuffer))) &&
        reinterpret_cast<std::uintptr_t>(mappedBuffer.Get()) == buffer(sceneLayout.records))
        submittedOwners.invalidate();
}
void configure(std::uintptr_t base, const SceneProfile* profile) noexcept {
    if (configured)
        return;
    configured = true;
    sceneProfile = base ? profile : nullptr;
    hashesOk = sceneProfile != nullptr;
    sceneBase = hashesOk ? base : 0;
    septemberScene = hashesOk && sceneProfile->september;
    sceneLayout = hashesOk ? sceneProfile->layout : SceneLayout{};
    layoutRequested.store(hashesOk, std::memory_order_release);
    HMODULE self = nullptr;
    wchar_t path[32768]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&configure), &self)) {
        const auto n = GetModuleFileNameW(self, path, 32768);
        if (n && n < 32768) {
            directory.assign(path, n);
            directory.resize(directory.find_last_of(L"\\/") + 1);
        }
    }
}
void stall_report() noexcept {
    const auto producerSnapshot = producers.snapshot();
    const auto& producerTable = producerSnapshot.entries;
    const auto producerTableCount = producerSnapshot.count;

    if (!sequenceV2)
        return;
    std::array<OwnerClass, 256> ownerSnapshot;
    unsigned ownerCount = 0, linkOffset = 0, linkDelta = 0;
    {
        std::lock_guard<std::mutex> lock(ownerClassMutex);
        ownerSnapshot = ownerClasses;
        ownerCount = ownerClassCount;
        linkOffset = discoveredLinkOffset;
        linkDelta = discoveredLinkDelta;
    }
    std::ofstream f(directory + L"dolly_owner_stall.txt", std::ios::binary | std::ios::trunc);
    if (!f)
        return;
    f << "framesSealed " << framesSealed << " framesWritten " << framesWritten << " framesDropped "
      << framesDropped << " colorIndex " << colorIndex << " used " << used.load() << " dropped "
      << dropped.load() << " stall " << (sequenceStall ? 1 : 0) << " slow "
      << (sequenceWriterSlow ? 1 : 0) << " refused "
      << sequence_writer().refused() << " writerErr " << (sequence_writer().error() ? 1 : 0)
      << " firstSeal " << (firstSeal ? firstSeal - started : 0) << " lastSeal "
      << (lastSeal ? lastSeal - started : 0) << " link " << linkOffset << " delta " << linkDelta
      << " owners " << ownerCount << " now " << (GetTickCount64() - started) << " replay "
      << lastSealedReplayTime << " meshFrameSet " << (meshFrameSet ? 1 : 0) << " meshFrame "
      << meshFrame << " lastDrawEpoch " << lastDrawEpoch << " startPresent " << startPresent;
    unsigned players = 0;
    for (unsigned i = 0; i < ownerCount; ++i)
        if (ownerSnapshot[i].player)
            ++players;
    unsigned tableNow = 0;
    for (unsigned i = 0; i < producerTableCount; ++i)
        if (producerTable[i].frame == frame())
            ++tableNow;
    f << " players " << players << " producers " << producerTableCount << " tableNow " << tableNow
      << " parent " << parentFieldOffset << " particleEffects " << particleEffectsSeen.load()
      << " particleColls " << particleCollsVisited.load() << " particleRms "
      << particleRmsMatched.load() << " particleCmdls " << particleCmdlsSeen.load()
      << " particleCmdlPromoted " << particleCmdlPromoted.load() << " particleCmdlFail "
      << particleCmdlFail.load() << " particleScene0Owner "
      << particleScene0Owner.load() << " particleScenes " << particleScenesCount.load()
      << " particleHits "
      << particleScenesHits.load() << " particleCpPlayers " << particleCpPlayers.load()
      << " particleOwnerOnly " << particleOwnerOnlyModels.load() << "\n";
    f << "slotWaits " << sequenceSlotWaits << " slotWaitMaxMs " << sequenceSlotWaitMax
      << " slotWaitTimeouts " << sequenceSlotTimeouts << "\n";
    f << "blends over " << blendOver << " darken " << blendDarken << " other " << blendOther
      << " skipped " << blendSkip << " records valid " << recordValid << " invalid "
      << recordInvalid << " validateStall " << validateStall << "\n";
    f << "dbg";
    for (int i = 0; i < 24; ++i)
        f << " " << i << "=" << dbg[i];
    f << "\n";
    f << "publish calls " << publishCalls << " valid " << publishValid << " max " << maxAuthored
      << " last " << lastAuthored << " lastAge "
      << (lastAuthoredTick ? GetTickCount64() - lastAuthoredTick : 0) << " lastAdvance "
      << (lastAdvancedTick ? GetTickCount64() - lastAdvancedTick : 0) << "\n";
    f << "present device first " << firstPresentDevice.load() << " last "
      << lastPresentDevice.load() << " changes " << presentDeviceChanges.load() << "\n";
    f << "calls draw " << drawHookCalls.load() << " producers " << producerCalls.load() << " known "
      << producerKnownCalls.load() << "\n";
    f << "imageAdmission " << (firstImageFailure.reason ? firstImageFailure.reason : "none")
      << " phase " << firstImageFailure.phase << " pinnedPhase " << firstImageFailure.pinned_phase
      << " previous " << firstImageFailure.previous << " epoch " << firstImageFailure.epoch
      << " generation " << firstImageFailure.generation << " pinnedGeneration "
      << firstImageFailure.pinned_generation << "\n";
    f << "buffers records " << buffer(sceneLayout.records) << " ids " << buffer(sceneLayout.ids)
      << " stack " << buffer(sceneLayout.stack) << " capacity " << buffer(sceneLayout.capacity)
      << " frame " << frame() << " presentEpoch " << presentEpoch.load() << "\n";
    for (unsigned i = 0; i < SequenceRing; ++i) {
        const auto& s = colorFrames[i];
        f << "ring " << i << " sealed " << (s.sealed ? 1 : 0) << " prepared "
          << (s.prepared ? 1 : 0) << " pend " << (s.capture.pending ? 1 : 0) << " complete "
          << (s.capture.complete ? 1 : 0) << " draws " << s.draws << " first " << s.first
          << " last " << s.last << " epoch " << s.epoch << " snapPend "
          << (ring_snapshots_pending(i) ? 1 : 0) << " w " << s.capture.width << " h "
          << s.capture.height << "\n";
    }
    for (std::size_t i = 0; i < gpuSlots.size(); ++i) {
        const auto& g = gpuSlots[i];
        if (g.used || g.pending)
            f << "slot " << i << " used " << (g.used ? 1 : 0) << " pend " << (g.pending ? 1 : 0)
              << " owner " << g.owner << " startEvent " << g.startEvent << " drawEvent "
              << g.drawEvent << "\n";
    }
    f.flush();
}
void arm_capture() noexcept {
    if (!events.ensure()) {
        status("rejected event ring allocation");
        captured = true;
        return;
    }
    if (captureGeneration.fetch_add(1, std::memory_order_acq_rel) + 1 == 0)
        captureGeneration.fetch_add(1, std::memory_order_acq_rel);
    startFrame = frame();
    startPresent = presentEpoch.load(std::memory_order_acquire);
    started = GetTickCount64();
    pacingProgressMs.store(started);
    pacingStage.store(0);
    pacingSealed.store(0);
    pacingRetired.store(0);
    LARGE_INTEGER nowQpc{}, freqQpc{};
    QueryPerformanceCounter(&nowQpc);
    QueryPerformanceFrequency(&freqQpc);
    activeFramesWritten.store(0, std::memory_order_relaxed);
    activeFirstQpc.store(static_cast<std::uint64_t>(nowQpc.QuadPart), std::memory_order_relaxed);
    activeQpcFreq.store(static_cast<std::uint64_t>(freqQpc.QuadPart), std::memory_order_relaxed);
    if (sequenceV2 && !sequenceWriterReady) {
        sequenceWriterReady = sequence_writer().open(captureDirectory + L"dolly_owner_color_frame.bin", 4, sequenceV4);
        if (!sequenceWriterReady) {
            status("rejected sequence writer open");
            captured = true;
            return;
        }
    }
    captureOwnership.open();
    captureActive.store(true, std::memory_order_release);
    armed.store(true, std::memory_order_release);
    status(sequenceV2 ? "armed bounded player sequence capture"
                      : "armed four main-window presentation intervals, maximum 1500 ms");
}
void reset_capture() noexcept {
    submittedOwners.invalidate();
    producers.clear();
    for (auto& slot : gpuSlots) {
        slot.snapshot.release();
        slot = GpuSlot{};
    }
    for (auto& slot : mattes) {
        slot.capture.release_gpu();
        slot = MatteSlot{};
    }
    for (auto& slot : colorFrames) {
        slot.capture.release_gpu();
        slot = ColorFrame{};
    }
    for (unsigned i = 0; i < std::min(used.load(), Capacity); ++i) {
        if (events)
            events[i] = Event{};
        completed[i].store(false, std::memory_order_relaxed);
    }
    used.store(0);
    dropped.store(0);
    samplingDone.store(false);
    attempted = captured = false;
    sequenceWriterReady = false;
    colorIndex = framesSealed = framesWritten = framesDropped = 0;
    activeFramesWritten.store(0, std::memory_order_relaxed);
    activeFirstQpc.store(0, std::memory_order_relaxed);
    activeQpcFreq.store(0, std::memory_order_relaxed);
    sequenceStall = false;
    sequenceStallReason.store(nullptr);
    sequenceCadenceLost = false;
    sequenceWriterSlow = false;
    sequenceSlotWaits = sequenceSlotTimeouts = 0;
    sequenceSlotWaitMax = 0;
    firstImageFailure = {};
    firstSeal = lastSeal = drainStarted = 0;
    lastGpuPollMs = 0;
    producerProbeCount = drawProbeCount = captureLogCount = 0;
    timelineStarted = false;
    lastSealedReplayTime = -1.0;
    meshFrameSet = false;
    meshFrame = meshProducerFrame = 0;
    allowedCount = 0;
    playersOnly = false;
    npcsOnly = false;
    captureFps = 60;
    captureSpeed = 1.0;
    captureRequest.clear();
    scratchReady = sequenceV4 = false;
    scratchHex.clear();
    captureDirectory = directory;
    ownerFieldOffset = sceneNodeFieldOffset = parentFieldOffset = 0;
    recordValid = recordInvalid = validateStall = 0;
    blendOver = blendDarken = blendOther = blendSkip = 0;
    for (auto& x : dbg)
        x = 0;
    {
        std::lock_guard<std::mutex> lock(ownerClassMutex);
        ownerClassCount = ownerClassRotate = discoveredLinkOffset = discoveredLinkDelta = 0;
        discoveredLinkOffsetAtomic.store(0, std::memory_order_relaxed);
        stageHiddenPawnEntity = 0;
        ownerClassPlayerVersion.store(0, std::memory_order_relaxed);
    }
    {
        std::lock_guard<std::mutex> lock(particleScenesMutex);
        particleScenesCount.store(0, std::memory_order_relaxed);
        particleScenesFrame.store(0, std::memory_order_relaxed);
        particleScenesPlayerGen.store(0, std::memory_order_relaxed);
        particleEffectsSeen.store(0, std::memory_order_relaxed);
        particleCollsVisited.store(0, std::memory_order_relaxed);
        particleRmsMatched.store(0, std::memory_order_relaxed);
        particleCmdlsSeen.store(0, std::memory_order_relaxed);
        particleCmdlPromoted.store(0, std::memory_order_relaxed);
        particleCmdlFail.store(0, std::memory_order_relaxed);
        particleScene0Owner.store(0, std::memory_order_relaxed);
        particleScenesHits.store(0, std::memory_order_relaxed);
        particleCpPlayers.store(0, std::memory_order_relaxed);
        particleOwnerOnlyModels.store(0, std::memory_order_relaxed);
    }
    frameMeta.clear();
    eventSlots.reset();
}
void tick() noexcept {
    if (!configured || directory.empty())
        return;
    if (captured)
        producerCapture.finish();
    std::string requestText;
    if (captured || !attempted) {
        static ULONGLONG lastRequestPoll = 0;
        const auto now = GetTickCount64();
        if (now - lastRequestPoll < 100)
            return;
        lastRequestPoll = now;
        std::ifstream requestFile(directory + L"dolly_owner_start.txt");
        std::getline(requestFile, requestText);
    }
    if (requestText.size() > 2048)
        return;
    if (captured) {
        if (requestText.empty() || requestText == lastMarker || armed.load() ||
            captureActive.load() || !captureOwnership.closed())
            return;
        reset_capture();
    }
    if (!attempted) {
        if (GetFileAttributesW((directory + L"dolly_owner_start.txt").c_str()) ==
            INVALID_FILE_ATTRIBUTES)
            return;
        attempted = true;
        lastMarker = requestText;
        captureRequest = capture_marker_request(requestText);
        if (!hashesOk || !sceneBase ||
            value<std::uintptr_t>(sceneBase + sceneLayout.object) !=
                sceneBase + sceneLayout.table) {
            status("rejected exact module/layout gate");
            captured = true;
            return;
        }
        try {
            lastMarker = requestText;
            std::istringstream marker(requestText);
            std::string mode;
            marker >> mode >> allowedCount;
            sequenceV4 = mode == "color-sequence-v4";
            captureDirectory = directory;
            scratchHex.clear();
            scratchReady = false;
            sequenceV3 = sequenceV4 || mode == "color-sequence-v3";
            sequenceV2 = sequenceV3 || mode == "color-sequence-v2";
            sequenceMode = sequenceV2 || mode == "color-sequence-v1";
            aggregateMode = sequenceMode || mode == "color-aggregate-v1";
            colorMode = aggregateMode || mode == "color-guarded-v1";
            guardMode = colorMode || mode == "matte-guarded-v1";
            occlusionMode = guardMode || mode == "matte-occluded-v1";
            materialMode = occlusionMode || mode == "matte-material-v1";
            meshMode = materialMode || mode == "matte-meshes-v1";
            matteMode = meshMode || mode == "matte-redirect-v1";
            if ((mode != "gpu-snapshot-v1" && !matteMode) || allowedCount > allowedHandles.size()) {
                status("rejected GPU marker format/count");
                captured = true;
                return;
            }
            if (mode == "matte-meshes-v1" && allowedCount != 1) {
                status("rejected mesh mode requires one exact owner");
                captured = true;
                return;
            }
            for (unsigned i = 0; i < allowedCount; ++i)
                if (!(marker >> allowedHandles[i]) || !allowedHandles[i]) {
                    status("rejected GPU marker handles");
                    captured = true;
                    return;
                }
            if (sequenceV2) {
                unsigned cap = 0;
                if (!(marker >> cap) || cap < 2 || cap > SequenceMaxCap) {
                    status("rejected sequence frame cap");
                    captured = true;
                    return;
                }
                sequenceCap = cap;
                frameMeta.resize(cap);
            }
            std::string option;
            if (marker >> option) {
                unsigned offset = 0, back = 0;
                if ((option != "players" && option != "npcs") || !(marker >> offset) ||
                    offset < 8 || offset > 0x4000 || !(marker >> back) || back < 8 ||
                    back > 0x4000) {
                    status("rejected GPU marker option");
                    captured = true;
                    return;
                }
                playersOnly = true;
                npcsOnly = (option == "npcs");
                ownerFieldOffset = offset;
                sceneNodeFieldOffset = back;
            }
            std::string clockOption;
            if (marker >> clockOption) {
                if (clockOption == "parent") {
                    unsigned parent = 0;
                    if (!playersOnly || !(marker >> parent) || parent < 8 || parent > 0x4000) {
                        status("rejected GPU marker parent option");
                        captured = true;
                        return;
                    }
                    parentFieldOffset = parent;
                    clockOption.clear();
                    marker >> clockOption;
                }
                if (!clockOption.empty()) {
                    std::string requestOption;
                    if (clockOption != "fps" ||
                        !(marker >> captureFps >> requestOption >> captureRequest) ||
                        (captureFps != 30 && captureFps != 60 && captureFps != 120 &&
                         captureFps != 300 && captureFps != 600) ||
                        requestOption != "request" || captureRequest.size() != 32 ||
                        captureRequest.find_first_not_of("0123456789abcdef") != std::string::npos) {
                        status("rejected capture clock/request");
                        captured = true;
                        return;
                    }
                }
            }
            std::string speedOption;
            if (marker >> speedOption) {
                if (speedOption != "speed" || !(marker >> captureSpeed) ||
                    !std::isfinite(captureSpeed) || captureSpeed < .05 || captureSpeed > 4) {
                    status("rejected capture speed");
                    captured = true;
                    return;
                }
            }
            if (sequenceV4) {
                std::string scratchOption, extra;
                if (!playersOnly || speedOption != "speed" || !(marker >> scratchOption >> scratchHex) ||
                    scratchOption != "scratch" || (marker >> extra) ||
                    !scratch_directory(scratchHex, captureRequest, captureDirectory)) {
                    status("rejected scratch directory/request ownership");
                    captured = true;
                    return;
                }
            }
            scratchReady = sequenceV4;
            if (!playersOnly && allowedCount < 1) {
                status("rejected GPU marker format/count");
                captured = true;
                return;
            }
        } catch (...) {
            status("rejected GPU marker read");
            captured = true;
            return;
        }
        producerCapture.start(sequenceV2);
        wantDrawHooks.store(true, std::memory_order_release);
        started = GetTickCount64();
        status("waiting for observed game device draw hooks");
    }
    if (!producerInstalled) {
        const int hooks = drawHooks.load(std::memory_order_acquire);
        if (hooks == 0 && GetTickCount64() - started < 2000)
            return;
        if (hooks != 1) {
            status("rejected draw-hook installation or readiness timeout");
            captured = true;
            return;
        }
        if (!install(reinterpret_cast<void*>(sceneBase + sceneLayout.producer))) {
            status("rejected producer signature or hook installation");
            captured = true;
            return;
        }
        producerInstalled = true;
    }
    if (!armed.load() && !samplingDone.load())
        arm_capture();
    if (captured)
        return;
    if (sequenceV3 && sequenceWriterReady && sequence_writer().error())
        sequenceStall = true;
    if (playersOnly && armed.load(std::memory_order_acquire) &&
        !samplingDone.load(std::memory_order_acquire))
        warm_player_particle_scenes(frame());
    publish_pacing();
    const auto elapsed = GetTickCount64() - started;
    const auto sinceFirstSeal = firstSeal ? GetTickCount64() - firstSeal : 0;
    const bool stopRequested =
        sequenceV2 && GetFileAttributesW((directory + L"dolly_owner_stop.txt").c_str()) !=
                          INVALID_FILE_ATTRIBUTES;
    const bool captureFull =
        sequenceV2
            ? (sequenceStall || framesSealed >= sequenceCap || (stopRequested && framesSealed > 0))
            : presentEpoch.load(std::memory_order_acquire) - startPresent >= 4;
    const ULONGLONG captureBudget = sequenceV3   ? 120000ULL
                                    : sequenceV2 ? 1500ULL + 500ULL * sequenceCap
                                                 : 1500ULL;
    const auto lastProgress =
        (std::max)(pacingProgressMs.load(),
                   sequenceWriterReady ? sequence_writer().progress_ms() : std::uint64_t(0));
    const auto budgetElapsed =
        (sequenceV3 && firstSeal) ? GetTickCount64() - lastProgress : elapsed;
    const auto effectiveBudget = sequenceV3 && firstSeal ? CaptureStallTimeoutMs : captureBudget;
    if (armed.load(std::memory_order_acquire) && !samplingDone.load(std::memory_order_acquire) &&
        (captureFull || budgetElapsed >= effectiveBudget ||
         (!sequenceV3 && used.load() >= Capacity) || (stopRequested && framesSealed == 0))) {
        drainStarted = GetTickCount64();
        captureOwnership.begin_drain();
        samplingDone.store(true, std::memory_order_release);
        status(sequenceV2 ? "draining bounded sequence readbacks"
                          : "draining previously submitted GPU readbacks, maximum 250 ms");
    }
    const bool sequenceDrained = sequence_readbacks_drained();
    if (armed.load(std::memory_order_acquire) && samplingDone.load(std::memory_order_acquire) &&
        ((sequenceV3 ? (sequenceDrained || budgetElapsed >= CaptureStallTimeoutMs)
                     : capture_drain_finished(sequenceDrained, GetTickCount64() - drainStarted,
                                              sequenceV2)) ||
         (!sequenceV3 && used.load() >= Capacity))) {
        const bool deadline = sequenceV3
                                  ? budgetElapsed >= CaptureStallTimeoutMs
                                  : GetTickCount64() - drainStarted >= (sequenceV2 ? 3000 : 250);
        if (captureOwnership.try_close(deadline)) {
            armed.store(false, std::memory_order_release);
            captureActive.store(false, std::memory_order_release);
            submittedOwners.invalidate();
        }
    }
    if (!armed.load(std::memory_order_acquire) &&
        captureOwnership.finish_close()) {
        if (sequenceV2 && sequenceWriterReady) {
            sequence_writer().begin_finish();
            if (!sequence_writer().finish_ready())
                return;
        }
        const bool metaSaved = dump_frame_meta();
        const bool diagnosticSaved = dump((directory + L"dolly_owner_events.bin").c_str());
        const bool saved = capture_terminal_saved(sequenceV2, metaSaved, diagnosticSaved);
        stall_report();
        bool snapshotsVerified = recordValid > 0 && recordInvalid == 0;
        for (const auto& slot : gpuSlots)
            if (slot.used && (slot.pending || slot.mismatch))
                snapshotsVerified = false;
        for (const auto& slot : colorFrames)
            if (slot.truncated)
                snapshotsVerified = false;
        for (auto& slot : gpuSlots) {
            slot.snapshot.release();
            slot.pending = false;
        }
        for (auto& slot : mattes)
            slot.capture.release_gpu();
        for (auto& slot : colorFrames) {
            slot.capture.release_gpu();
            if (sequenceV2)
                std::vector<unsigned char>().swap(slot.capture.pixels);
        }
        const bool writerDrained =
            sequenceV2 ? (sequenceWriterReady && sequence_writer().finish()) : true;
        const bool sequenceComplete =
            (!sequenceV2 && (!sequenceMode || (colorIndex == 2 && snapshotsVerified))) ||
            capture_sequence_complete(writerDrained, sequenceStall, framesWritten, framesDropped,
                framesSealed, sequenceCap, sequence_writer().refused(), sequence_writer().error(),
                sequenceV3, sequenceCadenceLost);
        if (saved && sequenceComplete) {
            if (sequenceV2 && (framesSealed < sequenceCap || framesDropped)) {
                char buf[128];
                std::snprintf(buf, sizeof(buf),
                              "complete short sequence frames=%u dropped=%u cap=%u", framesWritten,
                              framesDropped, sequenceCap);
                status(buf);
            } else
                status(dropped.load() ? "complete with overflow; reject proof" : "complete");
        } else if (saved && dbg[6]) {
            char buf[192];
            std::snprintf(
                buf, sizeof(buf),
                "failed player layer draw verification queue is full (%u slots); incomplete output rejected",
                AggregateDrawLimit);
            status(buf);
        } else if (saved && sequence_writer().error()) {
            status(
                "failed Players scratch write or flush; raw capture kept; check storage free space and errors");
        } else if (saved && sequenceStallReason.load()) {
            char buf[192];
            std::snprintf(buf, sizeof(buf), "failed Players capture stopped: %s; raw capture kept",
                          sequenceStallReason.load());
            status(buf);
        } else if (saved && sequenceWriterSlow) {
            status(
                "failed Players storage made no progress for 30 seconds; raw capture kept; check free space or storage errors before retrying");
        } else if (saved && sequenceSlotTimeouts) {
            status("failed Players GPU readback made no progress for 30 seconds; raw capture kept");
        } else if (saved && sequenceV3 && (sequenceCadenceLost || framesWritten != sequenceCap)) {
            status(
                "failed player capture missed shot frames; keep capture data and retry at a lower FPS or a higher export speed (closer to 1x)");
        } else if (saved) {
            char buf[192];
            std::snprintf(
                buf, sizeof(buf),
                "failed incomplete sequence; reject proof frames=%u written=%u first=%llu last=%llu elapsed=%llu replay=%.3f stalled=%d refused=%u drainPending=%d",
                framesSealed, framesWritten, firstSeal ? firstSeal - started : 0ULL,
                lastSeal ? lastSeal - started : 0ULL, GetTickCount64() - started,
                lastSealedReplayTime, sequenceStall ? 1 : 0,
                sequenceV2 ? sequence_writer().refused() : 0u,
                sequenceV2 ? (any_frame_pending() || any_snapshot_pending()) ? 1 : 0 : 0);
            status(buf);
        } else
            status(sequenceV2 ? "failed to write Players frame metadata; check free space"
                              : "failed to write diagnostic");
        captured = true;
        producerCapture.finish();
        pacingStage.store(0);
        if (playersOnly && armed.load(std::memory_order_acquire) &&
        !samplingDone.load(std::memory_order_acquire))
        warm_player_particle_scenes(frame());
    publish_pacing();
    }
}
bool layout_hook_requested() noexcept {
    return layoutRequested.exchange(false, std::memory_order_acq_rel);
}
bool prime_creation_metadata() noexcept {
    if (originalLayout)
        return true;
    HMODULE resident = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&prime_creation_metadata), &resident))
        return false;
    ID3D11Device* device = nullptr;
    auto hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                              nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(hr)) {
        if (device)
            device->Release();
        device = nullptr;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                             nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    }
    const bool installed = SUCCEEDED(hr) && device && install_layout_hook(device);
    if (device)
        device->Release();
    return installed;
}
bool install_layout_hook(ID3D11Device* device) noexcept {
    if (!device || originalLayout)
        return false;
    const auto init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    auto** table = *reinterpret_cast<void***>(device);
    auto* target = table[11];
    auto* shaderTarget = table[12];
    auto* pixelTarget = table[15];
    if (MH_CreateHook(target, reinterpret_cast<void*>(&layout_hook),
                      reinterpret_cast<void**>(&originalLayout)) != MH_OK)
        return false;
    if (MH_CreateHook(shaderTarget, reinterpret_cast<void*>(&shader_hook),
                      reinterpret_cast<void**>(&originalShader)) != MH_OK) {
        MH_RemoveHook(target);
        originalLayout = nullptr;
        return false;
    }
    if (MH_CreateHook(pixelTarget, reinterpret_cast<void*>(&pixel_hook),
                      reinterpret_cast<void**>(&originalPixel)) != MH_OK) {
        MH_RemoveHook(target);
        MH_RemoveHook(shaderTarget);
        originalLayout = nullptr;
        originalShader = nullptr;
        return false;
    }
    if (MH_QueueEnableHook(target) != MH_OK || MH_QueueEnableHook(shaderTarget) != MH_OK ||
        MH_QueueEnableHook(pixelTarget) != MH_OK || MH_ApplyQueued() != MH_OK) {
        MH_DisableHook(target);
        MH_DisableHook(shaderTarget);
        MH_DisableHook(pixelTarget);
        MH_RemoveHook(target);
        MH_RemoveHook(shaderTarget);
        MH_RemoveHook(pixelTarget);
        originalLayout = nullptr;
        originalShader = nullptr;
        originalPixel = nullptr;
        return false;
    }
    return true;
}
bool draw_hooks_requested() noexcept {
    return wantDrawHooks.load(std::memory_order_acquire) &&
           drawHooks.load(std::memory_order_acquire) == 0;
}
void draw_hooks_result(bool installed) noexcept {
    drawHooks.store(installed ? 1 : -1, std::memory_order_release);
}
void set_pose_observer(PoseObserver observer) noexcept {
    poseObserver.store(observer, std::memory_order_release);
    if (observer)
        producerHideRequested.store(true, std::memory_order_release);
}
void set_scene_world_observer(SceneWorldObserver observer) noexcept {
    sceneWorldObserver.store(observer, std::memory_order_release);
    if (observer)
        producerHideRequested.store(true, std::memory_order_release);
}
void set_particle_effect_snapshot(ParticleEffectSnapshotFn fn) noexcept {
    particleSnapshotFn.store(fn, std::memory_order_release);
}
void set_entity_handle_resolver(EntityHandleResolverFn fn) noexcept {
    entityHandleResolverFn.store(fn, std::memory_order_release);
}
std::uint32_t pose_scene_frame() noexcept {
    return frame();
}
bool producer_hook_requested() noexcept {
    return producerHideRequested.load(std::memory_order_acquire) && !producerInstalled && sceneBase;
}
bool install_producer_hook() noexcept {
    if (producerInstalled || !sceneBase)
        return producerInstalled;
    producerHideRequested.store(false, std::memory_order_release);
    if (!install(reinterpret_cast<void*>(sceneBase + sceneLayout.producer)))
        return false;
    producerInstalled = true;
    return true;
}
void hide_report() noexcept {
    if (directory.empty())
        return;
    try {
        std::ofstream f(directory + L"dolly_hide_report.txt", std::ios::binary | std::ios::trunc);
        if (!f)
            return;
        f << "seen " << hiddenDrawsSeen.load(std::memory_order_relaxed) << " skipped "
          << hiddenDrawsSkipped.load(std::memory_order_relaxed) << " calls "
          << hiddenSetCalls.load(std::memory_order_relaxed) << " clears "
          << hiddenClearCalls.load(std::memory_order_relaxed) << " probes "
          << hiddenProbeCalls.load(std::memory_order_relaxed) << " lastSet "
          << hiddenLastSetFrame.load(std::memory_order_relaxed) << " lastClear "
          << hiddenLastClearFrame.load(std::memory_order_relaxed) << " setSite "
          << hiddenLastSetSite.load(std::memory_order_relaxed) << " clearSite "
          << hiddenLastClearSite.load(std::memory_order_relaxed) << " hooks "
          << drawHooks.load(std::memory_order_relaxed) << " producer "
          << (producerInstalled ? 1 : 0) << " frame " << frame() << "\n";
        f << "stage " << stageHidden.load(std::memory_order_relaxed) << " verified "
          << stageHideVerified.load(std::memory_order_relaxed) << " recycled "
          << stageHideRecycled.load(std::memory_order_relaxed) << " unverified "
          << stageHideUnverified.load(std::memory_order_relaxed) << "\n";
        f << "sites";
        for (unsigned i = 0; i < 16; ++i)
            if (auto count = hiddenSiteCounts[i].load(std::memory_order_relaxed))
                f << " " << i << "=" << count;
        f << "\n";
        f << "streamAudit draws " << hideAuditDraws.load() << " alternateTarget "
          << hideAuditOtherSlot.load() << " slots";
        for (unsigned slot = 0; slot < 32; ++slot)
            if (auto n = hideAuditSlots[slot].load())
                f << " " << slot << "=" << n;
        f << "\n";
    } catch (...) {
    }
}
void set_hidden_handle(std::uint32_t handle, unsigned site) noexcept {
    set_hidden_handles(handle, 0, site);
}
void set_hidden_handles(std::uint32_t handle, std::uint32_t other, unsigned site) noexcept {
    if (!handle) {
        handle = other;
        other = 0;
    }
    if (other == handle)
        other = 0;
    if (handle == hiddenHandle.load(std::memory_order_acquire) && other == hiddenOther.load())
        return;
    if (site < 16)
        hiddenSiteCounts[site].fetch_add(1, std::memory_order_relaxed);
    if (handle) {
        hideAuditDraws.store(0);
        hideAuditOtherSlot.store(0);
        for (auto& slot : hideAuditSlots)
            slot.store(0);
        hideAuditRemaining.store(256);
        hideAuditWindow.store(0);
        for (auto& slot : hideOwners)
            slot.store(0, std::memory_order_relaxed);
        hiddenDrawsSeen.store(0, std::memory_order_relaxed);
        hiddenDrawsSkipped.store(0, std::memory_order_relaxed);
        hiddenSetCalls.fetch_add(1, std::memory_order_relaxed);
        hiddenLastSetFrame.store(frame(), std::memory_order_relaxed);
        hiddenLastSetSite.store(site, std::memory_order_relaxed);
        hiddenHandle.store(handle, std::memory_order_release);
        hiddenOther.store(other, std::memory_order_release);
        hidingActive.store(true, std::memory_order_release);
        wantDrawHooks.store(true, std::memory_order_release);
        if (hashesOk)
            layoutRequested.store(true, std::memory_order_release);
        producerHideRequested.store(true, std::memory_order_release);
    } else {
        hidingActive.store(stageHidden.load(std::memory_order_acquire) != 0,
                           std::memory_order_release);
        hiddenHandle.store(0, std::memory_order_release);
        hiddenOther.store(0, std::memory_order_release);
        hiddenClearCalls.fetch_add(1, std::memory_order_relaxed);
        hiddenLastClearFrame.store(frame(), std::memory_order_relaxed);
        hiddenLastClearSite.store(site, std::memory_order_relaxed);
        hide_report();
    }
}
std::uint32_t hidden_handle() noexcept {
    return hiddenHandle.load(std::memory_order_acquire);
}
void set_stage_hidden_handle(std::uint32_t handle) noexcept {
    if (handle == stageHidden.load(std::memory_order_acquire))
        return;
    stageHidden.store(handle, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(ownerClassMutex);
        stageHiddenPawnEntity = 0;
    }
    if (handle) {
        stageHideVerified.store(0, std::memory_order_relaxed);
        stageHideRecycled.store(0, std::memory_order_relaxed);
        stageHideUnverified.store(0, std::memory_order_relaxed);
        hidingActive.store(true, std::memory_order_release);
        wantDrawHooks.store(true, std::memory_order_release);
        if (hashesOk)
            layoutRequested.store(true, std::memory_order_release);
        producerHideRequested.store(true, std::memory_order_release);
    } else {
        hidingActive.store(hiddenHandle.load(std::memory_order_acquire) != 0,
                           std::memory_order_release);
        hide_report();
    }
}
std::uint32_t stage_hidden_handle() noexcept {
    return stageHidden.load(std::memory_order_acquire);
}
bool is_capture_active() noexcept {
    return captureActive.load(std::memory_order_acquire);
}
bool active_capture_progress(std::uint64_t& frames_written, std::uint64_t& first_qpc,
                             std::uint64_t& qpc_frequency) noexcept {
    if (!captureActive.load(std::memory_order_acquire))
        return false;
    const auto written = activeFramesWritten.load(std::memory_order_acquire);
    const auto sealed = std::uint64_t(pacingSealed.load(std::memory_order_acquire));
    frames_written = written ? written : sealed;
    first_qpc = activeFirstQpc.load(std::memory_order_acquire);
    qpc_frequency = activeQpcFreq.load(std::memory_order_acquire);
    return true;
}
bool allow_draw(ID3D11DeviceContext* c, unsigned instances, unsigned first) noexcept {
    const std::uint32_t target = hiddenHandle.load(std::memory_order_relaxed);
    const std::uint32_t other = hiddenOther.load(std::memory_order_relaxed);
    const std::uint32_t stage = stageHidden.load(std::memory_order_relaxed);
    const std::uint32_t nowFrame = frame();
    const std::uint32_t hideFrame = mapPieceHideFrame.load(std::memory_order_acquire);
    const std::int32_t frameDelta = std::int32_t(nowFrame - hideFrame);
    const bool mapHide =
        mapPieceHideSeen.load(std::memory_order_acquire) &&
        (frameDelta >= -2 && frameDelta <= 2);
    if (!target && !stage && !mapHide)
        return true;
    hiddenProbeCalls.fetch_add(1, std::memory_order_relaxed);
    const bool capturing = captureActive.load(std::memory_order_acquire);
    const bool heroHideActive =
        hidingActive.load(std::memory_order_acquire) && (!capturing || stage != 0);
    if ((!heroHideActive && !mapHide) || !c || instances != 1)
        return true;
    hiddenDrawsSeen.fetch_add(1, std::memory_order_relaxed);
    ID3D11InputLayout* layout = nullptr;
    c->IAGetInputLayout(&layout);
    if (!layout)
        return true;
    LayoutInfo info{};
    UINT size = sizeof(info);
    const bool have =
        SUCCEEDED(layout->GetPrivateData(LayoutKey, &size, &info)) && size == sizeof(info);
    layout->Release();
    if (!have || info.w[2] >= 32)
        return true;
    const unsigned slot = static_cast<unsigned>(info.w[2]);
    ID3D11Buffer* vb = nullptr;
    UINT stride = 0, offset = 0;
    c->IAGetVertexBuffers(slot, 1, &vb, &stride, &offset);
    const auto identity = buffer(sceneLayout.ids);
    const bool isIdentity = vb && reinterpret_cast<std::uintptr_t>(vb) == identity;
    if (vb)
        vb->Release();
    unsigned primaryIndex = 0;
    const bool primaryMatch =
        isIdentity &&
        hide_instance_index(instances, stride, offset, info.w[4], first, HideSlots, primaryIndex) &&
        hide_owner_matches(hideOwners[primaryIndex].load(), target, frame());
    if (primaryMatch)
        hideAuditWindow.store(16);
    unsigned budget = hideAuditRemaining.load(std::memory_order_relaxed);
    unsigned window = hideAuditWindow.load(std::memory_order_relaxed);
    while (window && !hideAuditWindow.compare_exchange_weak(window, window - 1)) {
    }
    if (!window)
        budget = 0;
    while (budget && !hideAuditRemaining.compare_exchange_weak(budget, budget - 1)) {
    }
    if (budget && identity) {
        hideAuditDraws.fetch_add(1);
        ID3D11Buffer* streams[32]{};
        UINT strides[32]{}, offsets[32]{};
        c->IAGetVertexBuffers(0, 32, streams, strides, offsets);
        bool alternate = false;
        for (unsigned candidate = 0; candidate < 32; ++candidate) {
            const bool tagged = streams[candidate] &&
                                reinterpret_cast<std::uintptr_t>(streams[candidate]) == identity;
            if (streams[candidate])
                streams[candidate]->Release();
            unsigned index = 0;
            if (tagged &&
                hide_instance_index(instances, strides[candidate], offsets[candidate], info.w[4],
                                    first, HideSlots, index) &&
                hide_owner_matches(hideOwners[index].load(), target, frame())) {
                hideAuditSlots[candidate].fetch_add(1);
                alternate |= candidate != slot;
            }
        }
        if (alternate)
            hideAuditOtherSlot.fetch_add(1);
    }
    if (!isIdentity)
        return true;
    unsigned index = 0;
    if (!hide_instance_index(instances, stride, offset, info.w[4], first, HideSlots, index))
        return true;
    const std::uint64_t entry = hideOwners[index].load(std::memory_order_acquire);
    const std::uint64_t now = frame();
    const bool attachHit =
        !capturing &&
        (hide_owner_matches(entry, target, now) || hide_owner_matches(entry, other, now));
    if (attachHit) {
        hiddenDrawsSkipped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (stage && hide_owner_matches(entry, stage, now)) {
        const std::uint64_t stored = hideRecords[index].load(std::memory_order_relaxed);
        std::uint32_t record[8]{};
        const bool readable = stored && scene_instance_record(index, record);
        const std::uint64_t live = readable ? hide_record_fingerprint(record) : 0;
        if (!stage_hide_matches(entry, stage, now, stored, readable, live)) {
            stageHideRecycled.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        (stored && readable ? stageHideVerified : stageHideUnverified)
            .fetch_add(1, std::memory_order_relaxed);
        hiddenDrawsSkipped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (mapHide && hide_owner_matches(entry, kHiddenMapPieceOwner, now)) {
        const std::uint64_t stored = hideRecords[index].load(std::memory_order_relaxed);
        std::uint32_t record[8]{};
        const bool readable = stored && scene_instance_record(index, record);
        const std::uint64_t live = readable ? hide_record_fingerprint(record) : 0;
        if (!stage_hide_matches(entry, kHiddenMapPieceOwner, now, stored, readable, live))
            return true;
        hiddenDrawsSkipped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}
void gpu_poll(ID3D11DeviceContext* c, bool force = true) noexcept {
    if (c->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return;
    const auto now = GetTickCount64();
    if (!force && now == lastGpuPollMs)
        return;
    lastGpuPollMs = now;
    for (auto& slot : colorFrames)
        if (slot.capture.pending && slot.polled != now) {
            slot.polled = now;
            const int result = slot.capture.poll(c);
            if (result) {
                pacing_progress();
                Write out(11);
                if (out.event) {
                    out.event->w[6] = slot.first;
                    out.event->w[7] = result == 1;
                    out.event->w[8] = static_cast<std::uint32_t>(slot.capture.failure);
                    out.event->w[9] = 1;
                }
            }
            if (sequenceV2 && result != 0 && slot.sealed && !slot.capture.complete)
                sequenceStall = true;
        }
    if (sequenceV2 && !sequenceStall) {
        unsigned guard = SequenceRing;
        while (guard-- && framesWritten < framesSealed) {
            const unsigned ring = framesWritten % SequenceRing;
            auto& slot = colorFrames[ring];
            if (!slot.sealed || slot.capture.pending || !slot.capture.complete)
                break;
            if (ring_snapshots_pending(ring))
                break;
            {
                bool mismatched = slot.truncated;
                for (unsigned i = 0; i < AggregateDrawLimit; ++i)
                    if (gpuSlots[ring * AggregateDrawLimit + i].mismatch)
                        mismatched = true;
                if (mismatched) {
                    // A draw whose record moved between submit and draw is not
                    // trusted: drop this frame and keep the take running so the
                    // layer only ever carries validated draws.
                    ++framesDropped;
                    sequenceStall = true;
                    if (const auto reason = capture_slot_failure(CaptureSlotStep::recycle,
                                                                 slot.capture.recycle(c)))
                        stall_sequence(reason);
                    slot.sealed = false;
                    slot.prepared = false;
                    slot.sceneObserved = false;
                    slot.draws = 0;
                    slot.truncated = false;
                    slot.first = slot.last = slot.epoch = 0;
                    slot.clock = CaptureImageClock{};
                    release_frame_slots(ring);
                    if (sequenceV3)
                        captureOwnership.image_retired();
                    continue;
                }
            }
            if (!slot.statsReported) {
                const auto* px = slot.capture.pixels.data();
                const std::size_t count =
                    static_cast<std::size_t>(slot.capture.width) * slot.capture.height;
                if (slot.capture.bytesPerPixel != 8 || !count ||
                    slot.capture.pixels.size() != count * 8) {
                    sequenceStall = true;
                    break;
                }
                slot.statsReported = true;
                if (capture_frame_audited(framesWritten)) {
                    std::size_t rgb = 0, alpha = 0;
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto* q = px + i * slot.capture.bytesPerPixel;
                        if (q[0] || q[1] || q[2] || q[3] || q[4] || q[5])
                            ++rgb;
                        if (q[6] || q[7])
                            ++alpha;
                    }
                    std::ofstream s(directory + L"dolly_owner_frame_stats.txt",
                                    framesWritten ? (std::ios::out | std::ios::app)
                                                  : (std::ios::out | std::ios::trunc));
                    if (s)
                        s << "frame " << framesWritten << " draws " << slot.draws << " rgb "
                          << rgb << " alpha " << alpha << " w " << slot.capture.width << " h "
                          << slot.capture.height << " request " << captureRequest << "\n";
                }
            }
            SequenceWriter::Submit submitted = SequenceWriter::Submit::failed;
            try {
                submitted =
                    !sequenceWriterReady ? SequenceWriter::Submit::failed
                    : sequenceV3 ? sequence_writer().submit(slot.header, std::move(slot.capture.pixels))
                    : sequence_writer().push_blocking(slot.header, std::move(slot.capture.pixels), 1500)
                        ? SequenceWriter::Submit::accepted
                        : SequenceWriter::Submit::failed;
            } catch (...) {
                stall_sequence("out of memory queuing a frame for storage");
                break;
            }
            if (submitted == SequenceWriter::Submit::waiting) {
                pacingStage.store(1);
                break;
            }
            if (submitted == SequenceWriter::Submit::failed) {
                if (!sequenceV3 && sequenceWriterReady && !sequence_writer().error())
                    sequenceWriterSlow = true;
                sequenceStall = true;
                break;
            }
            pacingStage.store(0);
            pacing_progress();
            ++framesWritten;
            activeFramesWritten.store(framesWritten, std::memory_order_release);
            const auto frameBytes = static_cast<std::size_t>(slot.capture.width) *
                                    slot.capture.height * slot.capture.bytesPerPixel;
            slot.capture.pixels = sequence_writer().take_buffer(frameBytes);
            if (slot.capture.pixels.size() != frameBytes)
                stall_sequence("out of memory for the next frame buffer");
            if (const auto reason =
                    capture_slot_failure(CaptureSlotStep::recycle, slot.capture.recycle(c)))
                stall_sequence(reason);
            slot.sealed = false;
            slot.prepared = false;
            slot.sceneObserved = false;
            slot.statsReported = false;
            slot.draws = 0;
            slot.truncated = false;
            slot.first = slot.last = slot.epoch = 0;
            slot.clock = CaptureImageClock{};
            release_frame_slots(ring);
            if (sequenceV3)
                captureOwnership.image_retired();
        }
    }
    for (auto& slot : mattes)
        if (slot.capture.pending && slot.polled != now) {
            slot.polled = now;
            const int result = slot.capture.poll(c);
            if (result) {
                Write out(11);
                if (out.event) {
                    out.event->w[6] = slot.draw;
                    out.event->w[7] = result == 1;
                    out.event->w[8] = static_cast<std::uint32_t>(slot.capture.failure);
                }
            }
        }
    for (auto& slot : gpuSlots)
        if (slot.pending && slot.polled != now) {
            slot.polled = now;
            const int result = slot.snapshot.poll(c);
            if (!result)
                continue;
            pacing_progress();
            if (result != 1) {
                ++recordInvalid;
                slot.mismatch = true;
            }
            Write out(9);
            if (out.event) {
                auto* e = out.event;
                e->w[6] = slot.startEvent;
                e->w[7] = slot.drawEvent;
                e->w[8] = slot.snapshot.id;
                e->w[9] = result == 1;
                e->w[10] = static_cast<std::uint32_t>(slot.snapshot.failure);
                for (unsigned i = 0; i < 8; ++i)
                    e->w[14 + i] = slot.snapshot.record[i];
            }
            if (result == 1 && events && slot.startEvent &&
                slot.startEvent <= used.load(std::memory_order_acquire)) {
                const auto& request = events[slot.startEvent - 1];
                std::uint32_t expected[8]{};
                for (unsigned n = 0; n < 8; ++n)
                    expected[n] = static_cast<std::uint32_t>(request.w[18 + n]);
                const bool ok =
                    record_matches(slot.snapshot.id, static_cast<unsigned>(request.w[8]),
                                   slot.snapshot.record, expected);
                if (ok) {
                    slot.verified = true;
                    ++recordValid;
                } else {
                    ++recordInvalid;
                    slot.mismatch = true;
                }
            }
            slot.pending = false;
        }
    retire_failed_images();
}
// One bounded diagnostic dump of the draws that reach shot-aligned capture.
// It names the reason a draw was not captured and keeps the raw binding
// fields, so a game update's layout drift is visible instead of silent.
void draw_probe(const char* reason, const Event* e) noexcept {
    if (!aggregateMode || drawProbeCount >= 48)
        return;
    try {
        std::ofstream f(directory + L"dolly_owner_draws.txt",
                        drawProbeCount ? (std::ios::out | std::ios::app)
                                       : (std::ios::out | std::ios::trunc));
        if (!f)
            return;
        if (!drawProbeCount)
            f << "reason frame epoch type method vertices instances first records ids mask packed w112 w113 w114 w115 w116 w121 w122 w123 w125 w126 w127 w128 w129 w131 w132 w133 w134 w27 w28 w29\n";
        const auto slot = static_cast<unsigned>(e->w[114]);
        const auto packed = slot < 32 ? e->w[49 + slot * 2] : 0;
        f << reason << ' ' << e->w[4] << ' ' << e->w[135] << ' ' << e->w[7] << ' ' << e->w[8] << ' '
          << e->w[9] << ' ' << e->w[10] << ' ' << e->w[11] << ' ' << e->w[25] << ' ' << e->w[46]
          << ' ' << e->w[45] << ' ' << packed << ' ' << e->w[112] << ' ' << e->w[113] << ' '
          << e->w[114] << ' ' << e->w[115] << ' ' << e->w[116] << ' ' << e->w[121] << ' '
          << e->w[122] << ' ' << e->w[123] << ' ' << e->w[125] << ' ' << e->w[126] << ' '
          << e->w[127] << ' ' << e->w[128] << ' ' << e->w[129] << ' ' << e->w[131] << ' '
          << e->w[132] << ' ' << e->w[133] << ' ' << e->w[134] << ' ' << e->w[27] << ' ' << e->w[28]
          << ' ' << e->w[29] << " request " << captureRequest << '\n';
        f.flush();
        ++drawProbeCount;
    } catch (...) {
    }
}
void gpu_select(ID3D11DeviceContext* c, Event* e, bool scratch) noexcept {
    lastDrawEpoch = e->w[135];
    if (sequenceMode &&
        (e->w[135] == startPresent ||
         (sequenceV2 ? (framesSealed >= sequenceCap || sequenceStall ||
                        colorFrames[colorIndex].sealed || colorFrames[colorIndex].capture.pending ||
                        colorFrames[colorIndex].capture.complete)
                     : colorIndex >= 2))) {
        ++dbg[0];
        return;
    }
    if (sequenceV3) {
        // Match color admission: one image per advancing authored view. Keep
        // real sub-tick timestamps; FPS quantization discards valid images.
        const double authored = authoredReplayTime.load(std::memory_order_acquire);
        if (!capture_draw_phase(lastSealedReplayTime, authored)) {
            ++dbg[1];
            return;
        }
    }
    if (matteMode && (e->w[8] != 2 || (!meshMode && e->w[9] < 10000))) {
        ++dbg[2];
        return;
    }
    if (meshMode && meshFrameSet && e->w[135] != meshFrame) {
        ++dbg[3];
        return;
    }
    if (e->w[121] != 1 || e->w[122] != 0 || e->w[123] != 1 || !(e->w[125] & 1) || e->w[126] != 1 ||
        e->w[127] != D3D_SIT_STRUCTURED || e->w[128] != 1 || !e->w[129] ||
        e->w[131] != DXGI_FORMAT_R16G16B16A16_FLOAT || e->w[132] < 640 || e->w[133] < 360 ||
        e->w[134] != 1) {
        ++dbg[4];
        if (e->w[45])
            draw_probe("shape", e);
        return;
    }
    if (sequenceV3 && e->w[7] == D3D11_DEVICE_CONTEXT_IMMEDIATE && e->w[130]) {
        auto& image = colorFrames[colorIndex];
        const double phase = authoredReplayTime.load(std::memory_order_acquire);
        if (!image.clock.accept(e->w[135], phase)) {
            sequenceCadenceLost = sequenceStall = true;
            return;
        }
        if (!image.prepared) {
            bool ready = false;
            try {
                ready = image.capture.reusable_for(c, static_cast<unsigned>(e->w[132]),
                                                   static_cast<unsigned>(e->w[133])) ||
                        image.capture.prepare(c, static_cast<unsigned>(e->w[132]),
                                              static_cast<unsigned>(e->w[133]), nullptr, true, true);
            } catch (...) {
                stall_sequence("out of memory preparing a frame image");
                return;
            }
            if (!ready) {
                sequenceStall = true;
                return;
            }
            image.generation = captureGeneration.load(std::memory_order_acquire);
            image.epoch = e->w[135];
            image.prepared = true;
            image.sceneObserved = true;
            captureOwnership.retain_prepared();
        }
        if (image.epoch != e->w[135] || image.capture.width != e->w[132] ||
            image.capture.height != e->w[133] ||
            !image.capture.reusable_for(c, static_cast<unsigned>(e->w[132]),
                                        static_cast<unsigned>(e->w[133]))) {
            sequenceStall = true;
            return;
        }
    }
    draw_probe("color", e);
    // Ownership is decided where each producer is stored (players are
    // classified there), so this gate describes draw shape only. It must not
    // require a marker-supplied owner list: a players-only take sets no
    // allowedCount and would otherwise be refused before its first pairing.
    if (e->w[7] != 0 || e->w[10] != 1 || (e->w[8] != 2 && e->w[8] != 3)) {
        ++dbg[12];
        ++dbg[5];
        draw_probe("recordgate-a", e);
        return;
    }
    {
        if (e->w[112] != 1 || e->w[113] != 1 || e->w[114] >= 32) {
            ++dbg[13];
            ++dbg[5];
            draw_probe("recordgate-b", e);
            return;
        }
        if (e->w[115] != DXGI_FORMAT_R32_UINT || e->w[116] == 0xffffffff || e->w[117] != 1 ||
            e->w[118] != 1) {
            ++dbg[14];
            ++dbg[5];
            draw_probe("recordgate-c", e);
            return;
        }
    }
    unsigned slot = static_cast<unsigned>(e->w[114]);
    std::uint64_t offset = 0, index = 0;
    bool packedOk = false, shapeOk = false;
    std::optional<ProducerEntry> producer;
    for (unsigned candidate = 0; candidate < 32 && !producer; ++candidate) {
        if (candidate != e->w[114])
            continue;
        if (!(e->w[45] & (1ULL << candidate)))
            continue;
        const auto packed = e->w[49 + candidate * 2];
        const auto candidateOffset =
            static_cast<std::uint64_t>(packed >> 32) + e->w[116] + e->w[11] * 4;
        if ((packed & 0xffffffff) != 4 || candidateOffset > 0xffffffff || candidateOffset % 4)
            continue;
        packedOk = true;
        const auto candidateIndex = candidateOffset / 4;
        if (e->w[27] != 32 || e->w[28] != 0 || candidateIndex >= e->w[29])
            continue;
        if (!shapeOk) {
            shapeOk = true;
            slot = candidate;
            offset = candidateOffset;
            index = candidateIndex;
        }
        const auto found = submittedOwners.lookup(e->w[6], e->w[25], candidateIndex);
        if (!found)
            continue;
        if (!found->owner)
            continue;
        ++dbg[18];
        producer = found;
        slot = candidate;
        offset = candidateOffset;
        index = candidateIndex;
    }
    if (!packedOk) {
        ++dbg[8];
        draw_probe("packed", e);
        return;
    }
    if (!shapeOk) {
        ++dbg[9];
        draw_probe("record", e);
        return;
    }
    const unsigned drawLimit = aggregateMode ? AggregateDrawLimit : meshMode ? 8u : 3u;
    const unsigned firstSlot = sequenceMode ? colorIndex * AggregateDrawLimit : 0;
    GpuSlot* target = available_draw_slot(firstSlot, drawLimit);
    if (!producer) {
        ++dbg[7];
        draw_probe("noproducer", e);
        producer_probe(e->w[4], e);
        return;
    }
    if (!target) {
        ++dbg[6];
        if (aggregateMode) {
            colorFrames[sequenceMode ? colorIndex : 0].truncated = true;
            sequenceStall = true;
        }
        return;
    }
    bool taken = false;
    for (auto& candidate : gpuSlots)
        taken |= candidate.used && candidate.owner == producer->owner;
    if (!meshMode && taken) {
        ++dbg[17];
        ++dbg[7];
        return;
    }
    ID3D11ShaderResourceView* srv = nullptr;
    c->VSGetShaderResources(1, 1, &srv);
    ID3D11Resource* resource = nullptr;
    ID3D11Buffer* records = nullptr;
    if (srv) {
        srv->GetResource(&resource);
        srv->Release();
    }
    if (resource) {
        resource->QueryInterface(__uuidof(ID3D11Buffer), reinterpret_cast<void**>(&records));
        resource->Release();
    }
    ID3D11Buffer* ids = nullptr;
    UINT stride = 0, base = 0;
    c->IAGetVertexBuffers(slot, 1, &ids, &stride, &base);
    if (!(records && ids && reinterpret_cast<std::uintptr_t>(records) == e->w[25] &&
          reinterpret_cast<std::uintptr_t>(ids) == e->w[46])) {
        ++dbg[10];
        draw_probe("identity", e);
    }
    if (records && ids && reinterpret_cast<std::uintptr_t>(records) == e->w[25] &&
        reinterpret_cast<std::uintptr_t>(ids) == e->w[46]) {
        auto commitStart = [&] {
            Write start(8);
            if (!start.event) {
                ++dbg[11];
                draw_probe("noevent", e);
            }
            if (start.event && events) {
                auto* out = start.event;
                target->used = true;
                target->owner = producer->owner;
                target->startEvent = std::uint64_t(out - events.get()) + 1;
                target->drawEvent = std::uint64_t(e - events.get()) + 1;
                if (sequenceV3) {
                    eventSlots.retain(static_cast<unsigned>(target->startEvent - 1));
                    eventSlots.retain(static_cast<unsigned>(target->drawEvent - 1));
                }
                out->w[6] = target->drawEvent;
                out->w[7] = producer->event;
                out->w[8] = index;
                out->w[9] = target->owner;
                out->w[10] = e->w[25];
                out->w[11] = e->w[46];
                out->w[12] = offset;
                for (unsigned n = 0; n < 8; ++n)
                    out->w[18 + n] = producer->record[n];
                out->w[26] = producer->frame;
                target->pending = target->snapshot.begin(c, records, ids, static_cast<UINT>(offset),
                                                         static_cast<UINT>(index));
                target->mismatch = !target->pending;
                if (!target->pending && sequenceV2)
                    sequenceStall = true;
                out->w[13] = target->pending;
                out->w[14] = static_cast<std::uint32_t>(target->snapshot.failure);
                if (target->pending && matteMode && e->w[8] == 2 &&
                    (meshMode || !mattes[0].attempted)) {
                    pendingMatteDraw = target->drawEvent;
                    pendingMatteGeneration = captureGeneration.load(std::memory_order_acquire);
                    pendingMatteSlot =
                        meshMode ? static_cast<unsigned>(target - gpuSlots.data()) : 0;
                    if (meshMode && !meshFrameSet) {
                        meshFrame = e->w[135];
                        meshProducerFrame = producer->frame;
                        meshFrameSet = true;
                    }
                }
            }
        };
        if (scratch) {
            Write drawWrite(2);
            if (!drawWrite.event) {
                records->Release();
                ids->Release();
                return;
            }
            *drawWrite.event = *e;
            e = drawWrite.event;
            commitStart();
        } else
            commitStart();
    }
    if (records)
        records->Release();
    if (ids)
        ids->Release();
}
static void gather_draw(ID3D11DeviceContext* c, Event* e, unsigned method, unsigned vertices,
                        unsigned instances, unsigned first) noexcept {
    e->w[135] = presentEpoch.load(std::memory_order_acquire);
    e->w[6] = reinterpret_cast<std::uintptr_t>(c);
    e->w[7] = c->GetType();
    e->w[8] = method;
    e->w[9] = vertices;
    e->w[10] = instances;
    e->w[11] = first;
    e->w[12] = ~std::uint64_t(0);
    const auto identity = buffer(sceneLayout.ids);
    ID3D11Buffer* vb[32]{};
    UINT strides[32]{}, offsets[32]{};
    c->IAGetVertexBuffers(0, 32, vb, strides, offsets);
    e->w[46] = identity;
    for (unsigned i = 0; i < 32; ++i) {
        e->w[48 + 2 * i] = reinterpret_cast<std::uintptr_t>(vb[i]);
        e->w[49 + 2 * i] = (std::uint64_t(offsets[i]) << 32) | strides[i];
        if (vb[i]) {
            if (reinterpret_cast<std::uintptr_t>(vb[i]) == identity && identity) {
                e->w[45] |= std::uint64_t(1) << i;
                if (e->w[12] != ~std::uint64_t(0))
                    e->w[16] = 1;
                e->w[12] = i;
                e->w[13] = offsets[i];
                e->w[14] = strides[i];
                e->w[15] = identity;
            }
            vb[i]->Release();
        }
    }
    ID3D11ShaderResourceView* srv[4]{};
    c->VSGetShaderResources(0, 4, srv);
    for (unsigned i = 0; i < 4; ++i)
        if (srv[i]) {
            const unsigned at = 18 + i * 6;
            e->w[at] = reinterpret_cast<std::uintptr_t>(srv[i]);
            D3D11_SHADER_RESOURCE_VIEW_DESC view{};
            srv[i]->GetDesc(&view);
            ID3D11Resource* resource = nullptr;
            srv[i]->GetResource(&resource);
            if (resource) {
                ID3D11Buffer* b = nullptr;
                if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Buffer),
                                                       reinterpret_cast<void**>(&b)))) {
                    D3D11_BUFFER_DESC d{};
                    b->GetDesc(&d);
                    e->w[at + 1] = reinterpret_cast<std::uintptr_t>(b);
                    e->w[at + 2] = d.ByteWidth;
                    e->w[at + 3] = d.StructureByteStride;
                    if (view.ViewDimension == D3D11_SRV_DIMENSION_BUFFER ||
                        view.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX) {
                        e->w[at + 4] = view.Buffer.FirstElement;
                        e->w[at + 5] = view.Buffer.NumElements;
                    }
                    b->Release();
                }
                resource->Release();
            }
            srv[i]->Release();
        }
    ID3D11InputLayout* layout = nullptr;
    c->IAGetInputLayout(&layout);
    e->w[42] = reinterpret_cast<std::uintptr_t>(layout);
    if (layout) {
        LayoutInfo info{};
        UINT size = sizeof(info);
        if (SUCCEEDED(layout->GetPrivateData(LayoutKey, &size, &info)) && size == sizeof(info))
            for (unsigned i = 0; i < 8; ++i)
                e->w[112 + i] = info.w[i];
        layout->Release();
    }
    e->w[43] = buffer(sceneLayout.transforms);
    e->w[44] = buffer(sceneLayout.records);
    ID3D11VertexShader* shader = nullptr;
    c->VSGetShader(&shader, nullptr, nullptr);
    e->w[120] = reinterpret_cast<std::uintptr_t>(shader);
    if (shader) {
        ShaderInfo info{};
        UINT size = sizeof(info);
        if (SUCCEEDED(shader->GetPrivateData(ShaderKey, &size, &info)) && size == sizeof(info))
            for (unsigned i = 0; i < 8; ++i)
                e->w[121 + i] = info.w[i];
        shader->Release();
    }
    ID3D11RenderTargetView* target = nullptr;
    ID3D11DepthStencilView* depthView = nullptr;
    c->OMGetRenderTargets(1, &target, &depthView);
    e->w[129] = reinterpret_cast<std::uintptr_t>(target);
    e->w[130] = reinterpret_cast<std::uintptr_t>(depthView);
    if (target) {
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        target->GetDesc(&desc);
        e->w[131] = desc.Format;
        ID3D11Resource* resource = nullptr;
        target->GetResource(&resource);
        if (resource) {
            ID3D11Texture2D* texture = nullptr;
            if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D),
                                                   reinterpret_cast<void**>(&texture)))) {
                D3D11_TEXTURE2D_DESC d{};
                texture->GetDesc(&d);
                e->w[132] = d.Width;
                e->w[133] = d.Height;
                e->w[134] = d.SampleDesc.Count;
                texture->Release();
            }
            resource->Release();
        }
        target->Release();
    }
    if (depthView)
        depthView->Release();
}
void draw(ID3D11DeviceContext* c, unsigned method, unsigned vertices, unsigned instances,
          unsigned first) noexcept {
    if (!captureActive.load(std::memory_order_acquire))
        return;
    CaptureCallbackPin callback(captureOwnership, samplingDone.load(std::memory_order_acquire) ? 12 : 2);
    if (!callback)
        return;
    ++drawHookCalls;
    pendingMatteDraw = 0;
    if (samplingDone.load(std::memory_order_acquire)) {
        static thread_local ULONGLONG lastPoll = 0;
        const auto now = GetTickCount64();
        if (c && c->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE && now != lastPoll) {
            lastPoll = now;
            Write pin(12);
            if (pin.event)
                gpu_poll(c);
        }
        return;
    }
    if (!c)
        return;
    if (sequenceV2) {
        if (c->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            return;
        gpu_poll(c, false);
        const auto epoch = presentEpoch.load(std::memory_order_relaxed);
        lastDrawEpoch = epoch;
        const auto& currentSlot = colorFrames[colorIndex];
        if (sequenceMode &&
            (epoch == startPresent || framesSealed >= sequenceCap || sequenceStall ||
             currentSlot.sealed || currentSlot.capture.pending || currentSlot.capture.complete)) {
            ++dbg[0];
            return;
        }
        if (sequenceV3) {
            const double authored = authoredReplayTime.load(std::memory_order_acquire);
            if (!capture_draw_phase(lastSealedReplayTime, authored)) {
                ++dbg[1];
                return;
            }
        }
        if (matteMode && (method != 2 || (!meshMode && vertices < 10000))) {
            ++dbg[2];
            return;
        }
        if (meshMode && meshFrameSet && epoch != meshFrame) {
            ++dbg[3];
            return;
        }
        if (sequenceV3 && currentSlot.prepared &&
            (instances != 1 || (method != 2 && method != 3))) {
            ++dbg[12];
            ++dbg[5];
            return;
        }
        // Capture-only events: gather into a scratch record and commit it only
        // when the draw is selected, so unselected draws cannot exhaust the
        // bounded event buffer during a sequence. The scratch needs the same
        // standard header words a Write would have produced, because the
        // producer match compares its engine frame.
        Event scratch{};
        scratch.w[0] = 2;
        scratch.w[1] = GetCurrentThreadId();
        scratch.w[2] = stamp();
        scratch.w[4] = frame();
        gather_draw(c, &scratch, method, vertices, instances, first);
        gpu_select(c, &scratch, true);
        return;
    }
    Write write(2);
    auto* e = write.event;
    if (!e)
        return;
    gpu_poll(c);
    gather_draw(c, e, method, vertices, instances, first);
    gpu_select(c, e,
               false);
}
void redirect_indexed(ID3D11DeviceContext* c, unsigned n, unsigned instances, unsigned start,
                      int base, unsigned first, IndexedOriginal originalDraw) noexcept {
    const auto selected = pendingMatteDraw;
    pendingMatteDraw = 0;
    if (!selected || pendingMatteSlot >= mattes.size()) {
        originalDraw(c, n, instances, start, base, first);
        return;
    }
    CaptureCallbackPin callback(captureOwnership, 10);
    if (!callback || pendingMatteGeneration != captureGeneration.load(std::memory_order_acquire)) {
        originalDraw(c, n, instances, start, base, first);
        return;
    }
    auto& colorSlot = colorFrames[sequenceMode ? pendingMatteSlot / AggregateDrawLimit : 0];
    auto& colorAggregate = colorSlot.capture;
    auto& colorPrepared = colorSlot.prepared;
    auto& colorFirst = colorSlot.first;
    auto& colorLast = colorSlot.last;
    auto& colorEpoch = colorSlot.epoch;
    auto& colorDraws = colorSlot.draws;
    auto& slot = mattes[pendingMatteSlot];
    auto& matte = slot.capture;
    unsigned blendClass = 0;
    if (aggregateMode) {
        Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
        FLOAT factors[4]{};
        UINT mask = 0;
        c->OMGetBlendState(&blend, factors, &mask);
        D3D11_BLEND_DESC desc{};
        if (blend)
            blend->GetDesc(&desc);
        const auto& rt = desc.RenderTarget[0];
        const bool over =
            rt.BlendEnable && rt.SrcBlend == D3D11_BLEND_ONE &&
            rt.DestBlend == D3D11_BLEND_INV_SRC_ALPHA && rt.BlendOp == D3D11_BLEND_OP_ADD &&
            rt.SrcBlendAlpha == D3D11_BLEND_INV_DEST_ALPHA &&
            rt.DestBlendAlpha == D3D11_BLEND_ONE && rt.BlendOpAlpha == D3D11_BLEND_OP_ADD;
        const bool darken =
            rt.BlendEnable && rt.SrcBlend == D3D11_BLEND_ZERO &&
            rt.DestBlend == D3D11_BLEND_SRC_COLOR && rt.BlendOp == D3D11_BLEND_OP_ADD &&
            rt.SrcBlendAlpha == D3D11_BLEND_ONE && rt.DestBlendAlpha == D3D11_BLEND_ONE &&
            rt.BlendOpAlpha == D3D11_BLEND_OP_ADD;
        if (over) {
            ++blendOver;
            blendClass = 1;
        } else if (darken) {
            ++blendDarken;
            blendClass = 2;
        } else {
            ++blendOther;
            blendClass = 3;
        }
    }
    if (slot.attempted) {
        originalDraw(c, n, instances, start, base, first);
        return;
    }
    slot.attempted = true;
    {
        const auto& gpuStart = gpuSlots[pendingMatteSlot];
        if (captureLogCount < 48 && events && gpuStart.startEvent &&
            gpuStart.startEvent <= used.load(std::memory_order_acquire)) {
            const auto& draw = events[selected - 1];
            const auto& startEvent = events[gpuStart.startEvent - 1];
            std::ofstream g(directory + L"dolly_owner_captures.txt",
                            captureLogCount ? (std::ios::out | std::ios::app)
                                            : (std::ios::out | std::ios::trunc));
            if (g)
                g << "capture frame " << draw.w[4] << " index " << startEvent.w[8] << " owner "
                  << startEvent.w[9] << " producerFrame " << startEvent.w[26] << " method "
                  << draw.w[8] << " verts " << draw.w[9] << " instances " << draw.w[10] << " blend "
                  << (blendClass == 1   ? "over"
                      : blendClass == 2 ? "darken"
                                        : "other")
                  << " ps " << draw.w[120] << " target " << colorSlot.capture.width << "x"
                  << colorSlot.capture.height << " request " << captureRequest << "\n";
            ++captureLogCount;
        }
    }
    Write transaction(10);
    auto* out = transaction.event;
    if (!out || !events) {
        originalDraw(c, n, instances, start, base, first);
        return;
    }
    const auto& drawEvent = events[selected - 1];
    slot.draw = selected;
    slot.event = std::uint64_t(out - events.get()) + 1;
    out->w[6] = selected;
    bool called = false, captured = false;
    try {
        Microsoft::WRL::ComPtr<ID3D11PixelShader> material;
        if (colorMode) {
            Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
            FLOAT factors[4]{};
            UINT mask = 0;
            c->OMGetBlendState(&blend, factors, &mask);
            D3D11_BLEND_DESC desc{};
            if (blend)
                blend->GetDesc(&desc);
            else
                desc.RenderTarget[0].RenderTargetWriteMask = 15;
            const auto& rt = desc.RenderTarget[0];
            out->w[28] = rt.BlendEnable;
            out->w[29] = rt.SrcBlend;
            out->w[30] = rt.DestBlend;
            out->w[31] = rt.BlendOp;
            out->w[32] = rt.SrcBlendAlpha;
            out->w[33] = rt.DestBlendAlpha;
            out->w[34] = rt.BlendOpAlpha;
            out->w[35] = rt.RenderTargetWriteMask;
            const bool over =
                rt.BlendEnable && rt.SrcBlend == D3D11_BLEND_ONE &&
                rt.DestBlend == D3D11_BLEND_INV_SRC_ALPHA && rt.BlendOp == D3D11_BLEND_OP_ADD &&
                rt.SrcBlendAlpha == D3D11_BLEND_INV_DEST_ALPHA &&
                rt.DestBlendAlpha == D3D11_BLEND_ONE && rt.BlendOpAlpha == D3D11_BLEND_OP_ADD;
            const bool darken =
                rt.BlendEnable && rt.SrcBlend == D3D11_BLEND_ZERO &&
                rt.DestBlend == D3D11_BLEND_SRC_COLOR && rt.BlendOp == D3D11_BLEND_OP_ADD &&
                rt.SrcBlendAlpha == D3D11_BLEND_ONE && rt.DestBlendAlpha == D3D11_BLEND_ONE &&
                rt.BlendOpAlpha == D3D11_BLEND_OP_ADD;
            if (!aggregateMode &&
                ((rt.BlendEnable && !(over || darken)) || rt.RenderTargetWriteMask != 15))
                throw 3;
            out->w[27] = aggregateMode ? 2 : 1;
        }
        if (aggregateMode) {
            Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;
            c->PSGetShader(&ps, nullptr, nullptr);
            if (!ps)
                throw 1;
            out->w[12] = 2;
            out->w[13] = reinterpret_cast<std::uintptr_t>(ps.Get());
        }
        if (materialMode && !aggregateMode) {
            Microsoft::WRL::ComPtr<ID3D11PixelShader> originalPS;
            c->PSGetShader(&originalPS, nullptr, nullptr);
            UINT size = 0;
            if (!originalPS || FAILED(originalPS->GetPrivateData(PixelBytesKey, &size, nullptr)) ||
                size > 1024 * 1024)
                throw 1;
            std::vector<unsigned char> bytes(size);
            if (FAILED(originalPS->GetPrivateData(PixelBytesKey, &size, bytes.data())))
                throw 1;
            Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
            if (FAILED(D3DReflect(bytes.data(), bytes.size(), __uuidof(ID3D11ShaderReflection),
                                  reinterpret_cast<void**>(reflection.GetAddressOf()))))
                throw 1;
            D3D11_SHADER_DESC desc{};
            if (FAILED(reflection->GetDesc(&desc)))
                throw 1;
            bool target0 = false;
            for (UINT i = 0; i < desc.OutputParameters; ++i) {
                D3D11_SIGNATURE_PARAMETER_DESC out{};
                if (SUCCEEDED(reflection->GetOutputParameterDesc(i, &out)) &&
                    out.SystemValueType == D3D_NAME_TARGET && out.SemanticIndex == 0 &&
                    out.Register == 0 && out.ComponentType == D3D_REGISTER_COMPONENT_FLOAT32 &&
                    out.Mask == 15)
                    target0 = true;
            }
            if (!target0)
                throw 1;
            auto patched = material_white(bytes.data(), bytes.size(), !colorMode);
            if (patched.empty())
                throw 1;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            c->GetDevice(&device);
            if (FAILED(
                    device->CreatePixelShader(patched.data(), patched.size(), nullptr, &material)))
                throw 1;
            out->w[12] = 1;
            out->w[13] = reinterpret_cast<std::uintptr_t>(originalPS.Get());
            out->w[14] = bytes.size();
        }
        Microsoft::WRL::ComPtr<ID3D11VertexShader> originalVS, guardedVS;
        if (guardMode) {
            c->VSGetShader(&originalVS, nullptr, nullptr);
            UINT size = 0;
            if (!originalVS || FAILED(originalVS->GetPrivateData(VertexBytesKey, &size, nullptr)) ||
                size > 1024 * 1024)
                throw 2;
            std::vector<unsigned char> bytes(size);
            if (FAILED(originalVS->GetPrivateData(VertexBytesKey, &size, bytes.data())))
                throw 2;
            Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
            if (FAILED(D3DReflect(bytes.data(), bytes.size(), __uuidof(ID3D11ShaderReflection),
                                  reinterpret_cast<void**>(reflection.GetAddressOf()))))
                throw 2;
            D3D11_SHADER_DESC desc{};
            if (FAILED(reflection->GetDesc(&desc)))
                throw 2;
            unsigned position = 99;
            for (UINT i = 0; i < desc.OutputParameters; ++i) {
                D3D11_SIGNATURE_PARAMETER_DESC param{};
                if (SUCCEEDED(reflection->GetOutputParameterDesc(i, &param)) &&
                    param.SystemValueType == D3D_NAME_POSITION && param.Mask == 15)
                    position = param.Register;
            }
            if (!events)
                throw 2;
            const auto& gpu = gpuSlots[pendingMatteSlot];
            const auto& request = events[gpu.startEvent - 1];
            std::array<std::uint32_t, 8> expected{};
            for (unsigned i = 0; i < 8; ++i) {
                expected[i] = static_cast<std::uint32_t>(request.w[18 + i]);
                out->w[18 + i] = expected[i];
            }
            const auto id = static_cast<unsigned>(request.w[8]);
            auto patched = vertex_record_guard(bytes.data(), bytes.size(),
                                               static_cast<unsigned>(drawEvent.w[124]), position,
                                               id, expected);
            if (patched.empty())
                throw 2;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            c->GetDevice(&device);
            if (FAILED(device->CreateVertexShader(patched.data(), patched.size(), nullptr,
                                                  &guardedVS)))
                throw 2;
            out->w[16] = 1;
            out->w[17] = id;
            out->w[26] = reinterpret_cast<std::uintptr_t>(originalVS.Get());
        }
        auto renderOriginal = [&] {
            struct RestoreVS {
                ID3D11DeviceContext* c;
                ID3D11VertexShader* vs;
                ~RestoreVS() {
                    if (vs)
                        c->VSSetShader(vs, nullptr, 0);
                }
            } restore{c, originalVS.Get()};
            if (guardedVS)
                c->VSSetShader(guardedVS.Get(), nullptr, 0);
            called = true;
            originalDraw(c, n, instances, start, base, first);
        };
        if (aggregateMode) {
            if (sequenceV3) {
                const bool first = colorSlot.clock.phase < 0;
                if (!colorSlot.clock.accept(drawEvent.w[135],
                                           authoredReplayTime.load(std::memory_order_acquire))) {
                    sequenceCadenceLost = true;
                    throw 3;
                }
                if (first)
                    colorSlot.generation = captureGeneration.load(std::memory_order_acquire);
            }
            if (!colorPrepared) {
                if (colorAggregate.reusable_for(c, static_cast<unsigned>(drawEvent.w[132]),
                                                static_cast<unsigned>(drawEvent.w[133]))) {
                } else if (!colorAggregate.prepare(c, static_cast<unsigned>(drawEvent.w[132]),
                                                   static_cast<unsigned>(drawEvent.w[133]), nullptr,
                                                   true, true))
                    throw 3;
                colorPrepared = true;
                if (sequenceV3)
                    captureOwnership.retain_prepared();
                colorFirst = selected;
                colorEpoch = drawEvent.w[135];
            }
            if (colorEpoch != drawEvent.w[135] || colorAggregate.width != drawEvent.w[132] ||
                colorAggregate.height != drawEvent.w[133])
                throw 3;
            captured = colorAggregate.append(c, renderOriginal, true, true, true);
            out->w[36] = 1;
            if (captured) {
                ++colorDraws;
                if (!colorFirst)
                    colorFirst = selected;
                colorLast = selected;
            }

        } else
            captured = matte.begin(c, static_cast<unsigned>(drawEvent.w[132]),
                                   static_cast<unsigned>(drawEvent.w[133]), renderOriginal,
                                   material.Get(), occlusionMode, colorMode);
        out->w[15] = occlusionMode;
    } catch (...) {
        matte.failure = E_FAIL;
    }
    if (!called) {
        originalDraw(c, n, instances, start, base, first);
        called = true;
    }
    if (!captured) {
        gpuSlots[pendingMatteSlot].mismatch = true;
        if (sequenceV2)
            sequenceStall = true;
    }
    out->w[7] = called;
    out->w[8] = captured;
    out->w[9] = static_cast<std::uint32_t>(matte.failure);
    out->w[10] = aggregateMode ? colorAggregate.width : matte.width;
    out->w[11] = aggregateMode ? colorAggregate.height : matte.height;
    gpuSlots[pendingMatteSlot].redirected = captured;
}
void update(ID3D11DeviceContext* c, ID3D11Resource* destination, unsigned sub, const D3D11_BOX* box,
            const void* source, unsigned row, unsigned depth,
            UpdateOriginal originalUpdate) noexcept {
    if (!captureActive.load(std::memory_order_acquire)) {
        originalUpdate(c, destination, sub, box, source, row, depth);
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11Buffer> candidate;
    if (!c || !destination || FAILED(destination->QueryInterface(IID_PPV_ARGS(&candidate))) ||
        reinterpret_cast<std::uintptr_t>(candidate.Get()) != buffer(sceneLayout.records)) {
        originalUpdate(c, destination, sub, box, source, row, depth);
        return;
    }
    const auto revision = submittedOwners.invalidate();
    D3D11_BUFFER_DESC desc{};
    candidate->GetDesc(&desc);
    const std::uint64_t left = box ? box->left : 0;
    const std::uint64_t right = box ? box->right : desc.ByteWidth;
    const bool validRange =
        left < right && right <= desc.ByteWidth &&
        (!box || (box->top == 0 && box->front == 0 && box->bottom == 1 && box->back == 1));
    if (!source || sub || !validRange || desc.StructureByteStride != 32 ||
        desc.ByteWidth > 16 * 1024 * 1024 || c->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        originalUpdate(c, destination, sub, box, source, row, depth);
        return;
    }
    const auto generation = frame();
    const auto resource = reinterpret_cast<std::uintptr_t>(candidate.Get());
    thread_local std::vector<ProducerEntry> matchingProducers;
    producers.copy_matching_into(generation, resource, desc.ByteWidth / 32, matchingProducers);
    std::array<ProducerEntry, 512> selected{};
    unsigned count = 0;
    bool overflow = false;
    for (const auto& entry : matchingProducers) {
        std::uint32_t actual[8]{};
        const auto base = reinterpret_cast<std::uintptr_t>(source);
        const auto offset = entry.instance * 32;
        if (offset < left || offset + 32 > right)
            continue;
        const auto address = base + offset - left;
        if (address < base || !read(address, actual) ||
            !record_matches(static_cast<std::uint32_t>(entry.instance),
                            static_cast<std::uint32_t>(entry.instance), actual, entry.record))
            continue;
        if (count == selected.size()) {
            overflow = true;
            break;
        }
        selected[count++] = entry;
    }
    originalUpdate(c, destination, sub, box, source, row, depth);
    const bool published =
        !overflow && submittedOwners.publish(revision, reinterpret_cast<std::uintptr_t>(c),
                                             resource, selected.data(), count, candidate);
    if (!sequenceV2 && uploadUpdates.fetch_add(1) < 16) {
        Write write(18);
        if (auto* e = write.event) {
            e->w[6] = reinterpret_cast<std::uintptr_t>(c);
            e->w[7] = resource;
            e->w[8] = generation;
            e->w[9] = count;
            e->w[10] = published;
            e->w[11] = revision;
        }
    }
}
void present_boundary(ID3D11DeviceContext* c) noexcept {
    if (!captureActive.load(std::memory_order_acquire))
        return;
    CaptureCallbackPin callback(captureOwnership, 12);
    if (!callback)
        return;
    if (sequenceV3 && sequenceStall && c)
        gpu_poll(c);
    if (sequenceV2) {
        const auto now = GetTickCount64();
        if (now - lastTimeline >= 1000) {
            lastTimeline = now;
            try {
                std::ofstream t(directory + L"dolly_owner_timeline.txt",
                                timelineStarted ? (std::ios::out | std::ios::app)
                                                : (std::ios::out | std::ios::trunc));
                timelineStarted = true;
                t << (now - started) << " draw " << drawHookCalls.load() << " producers "
                  << producerCalls.load() << " known " << producerKnownCalls.load() << " draws "
                  << drawHookCalls.load() << " sealed " << framesSealed << " written "
                  << framesWritten << " presents " << presentEpoch.load() << " devChanges "
                  << presentDeviceChanges.load() << '\n';
            } catch (...) {
            }
        }
    }
    if (c) {
        ID3D11Device* device = nullptr;
        c->GetDevice(&device);
        const auto value = reinterpret_cast<std::uintptr_t>(device);
        if (device)
            device->Release();
        if (firstPresentDevice.load(std::memory_order_relaxed) == 0)
            firstPresentDevice.store(value, std::memory_order_relaxed);
        const auto previous = lastPresentDevice.exchange(value, std::memory_order_relaxed);
        if (previous && previous != value)
            presentDeviceChanges.fetch_add(1, std::memory_order_relaxed);
    }
    if (aggregateMode && (sequenceV2 ? framesSealed < sequenceCap : colorIndex < 2)) {
        auto& slot = colorFrames[colorIndex];
        const double sealPhase = authoredReplayTime.load(std::memory_order_acquire);
        const bool draining = captureOwnership.draining();
        if (sequenceV3) {
            const auto admission = capture_present_phase(lastSealedReplayTime, sealPhase,
                                                        slot.prepared && !slot.sealed, draining);
            if (admission == CaptureImageAdmission::missing ||
                admission == CaptureImageAdmission::inconsistent) {
                note_image_failure(admission == CaptureImageAdmission::missing
                    ? "missing_selected_image" : "inconsistent_live_clock", sealPhase, slot);
                sequenceCadenceLost = true;
                sequenceStall = true;
            }
        }
        const auto sealAction = sequenceV3
            ? capture_seal_image(pending_image(slot), captureGeneration.load(std::memory_order_acquire),
                                 presentEpoch.load(std::memory_order_acquire),
                                 lastSealedReplayTime, sealPhase, draining)
            : ((slot.prepared && !slot.sealed) ? CaptureSeal::seal : CaptureSeal::skip);
        if (sealAction == CaptureSeal::reject) {
            note_image_failure("invalid_prepared_image", sealPhase, slot);
            sequenceCadenceLost = true;
            sequenceStall = true;
        }
        if (sealAction == CaptureSeal::seal) {
            Write seal(14, capture_seal_permission(sequenceV3, sealAction));
            if (seal.event) {
                const std::uint64_t header[8] = {0x314641524c4f4344ULL,
                                                 slot.capture.width,
                                                 slot.capture.height,
                                                 slot.draws,
                                                 slot.first,
                                                 slot.last,
                                                 slot.epoch,
                                                 8};
                for (unsigned i = 0; i < 8; ++i)
                    slot.header[i] = header[i];
                slot.sealed = true;
                seal.event->w[6] = slot.epoch;
                seal.event->w[7] = slot.draws;
                const bool readback = slot.capture.finish(c);
                seal.event->w[8] = readback;
                if (sequenceV2)
                    if (const auto reason = capture_slot_failure(CaptureSlotStep::seal, readback))
                        stall_sequence(reason);
                if (sequenceV3)
                    captureOwnership.image_sealed();
                if (sequenceV2 && framesSealed < SequenceMaxCap) {
                    auto& meta = frameMeta[framesSealed];
                    const auto sealNow = GetTickCount64();
                    meta.replay_time = sequenceV3 ? slot.clock.phase : sealPhase;
                    meta.epoch = slot.epoch;
                    meta.draws = slot.draws;
                    meta.first = slot.first;
                    meta.last = slot.last;
                    meta.wall_ms = firstSeal ? sealNow - firstSeal : 0;
                    meta.delta_ms = lastSeal ? sealNow - lastSeal : 0;
                    if (!firstSeal)
                        firstSeal = sealNow;
                    lastSeal = sealNow;
                    if (sequenceV3) {
                        if (!capture_phase_advances(lastSealedReplayTime, meta.replay_time))
                            sequenceCadenceLost = true;
                        lastSealedReplayTime = meta.replay_time;
                    }
                }
                if (sequenceMode) {
                    ++framesSealed;
                    pacingSealed.store(framesSealed);
                    pacing_progress();
                    if (sequenceV2)
                        colorIndex = (colorIndex + 1) % SequenceRing;
                    else
                        ++colorIndex;
                    meshFrameSet = false;
                    meshFrame = meshProducerFrame = 0;
                }
            }
        }
    }
    if (sequenceV3 && !sequenceStall && framesSealed < sequenceCap && c &&
        c->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        const auto waitStart = GetTickCount64();
        CaptureProgressWatchdog watchdog;
        watchdog.reset(waitStart, pacingRetired.load() + sequence_writer().progress());
        bool waiting = false;
        for (;;) {
            gpu_poll(c);
            if (sequenceStall)
                break;
            if (GetFileAttributesW((directory + L"dolly_owner_stop.txt").c_str()) !=
                INVALID_FILE_ATTRIBUTES) {
                drainStarted = GetTickCount64();
                captureOwnership.begin_drain();
                samplingDone.store(true, std::memory_order_release);
            }
            const auto& next = colorFrames[colorIndex];
            const bool busy = next.sealed || next.capture.pending || next.capture.complete;
            const auto elapsed = GetTickCount64() - waitStart;
            watchdog.observe(GetTickCount64(), pacingRetired.load() + sequence_writer().progress());
            const auto action = capture_slot_wait(busy, captureOwnership.draining(),
                                                  watchdog.idle(GetTickCount64()));
            if (action != CaptureSlotWait::wait) {
                if (waiting && elapsed > sequenceSlotWaitMax)
                    sequenceSlotWaitMax = elapsed;
                if (action == CaptureSlotWait::timeout) {
                    ++sequenceSlotTimeouts;
                    sequenceWriterSlow = pacingStage.load() == 1;
                    note_image_failure("capture_slot_timeout",
                                       authoredReplayTime.load(std::memory_order_acquire), next);
                    sequenceStall = true;
                }
                break;
            }
            if (!waiting) {
                waiting = true;
                ++sequenceSlotWaits;
                c->Flush();
            }
            if (pacingStage.load() != 1)
                pacingStage.store(2);
            if (playersOnly && armed.load(std::memory_order_acquire) &&
        !samplingDone.load(std::memory_order_acquire))
        warm_player_particle_scenes(frame());
    publish_pacing();
            Sleep(pacingStage.load() == 1 ? 5 : 1);
        }
        pacingStage.store(0);
    }
    const auto prior = presentEpoch.fetch_add(1, std::memory_order_acq_rel);
    Write write(13);
    if (write.event) {
        write.event->w[6] = prior;
        write.event->w[7] = prior + 1;
    }
}
void command(ID3D11DeviceContext* c, ID3D11CommandList* list, unsigned kind) noexcept {
    if (!captureActive.load(std::memory_order_acquire))
        return;
    Write write(kind);
    if (!write.event)
        return;
    write.event->w[6] = reinterpret_cast<std::uintptr_t>(c);
    write.event->w[7] = reinterpret_cast<std::uintptr_t>(list);
}

void publish_stage_object_map(const StageObjectTag* items, std::size_t count) noexcept {
    std::lock_guard<std::mutex> lock(stageMapMutex);
    stageMapCount = (items && count > 0) ? (std::min)(count, stageMap.size()) : 0u;
    for (std::size_t i = 0; i < stageMapCount; ++i)
        stageMap[i] = items[i];
}

bool crypto_is_armed() noexcept {
    return gCryptoArmed.load(std::memory_order_relaxed);
}

void crypto_set_armed(bool enable, std::uint32_t layer_mask) noexcept {
    if (enable && (layer_mask & aov::kMaskCryptoAny) != 0u) {
        {
            std::lock_guard<std::mutex> lock(gCryptoMutex);
            gCryptoRegistry.reset_session();
            set_crypto_scene_dsv_tex(nullptr);
            gCryptoSceneW = 0;
            gCryptoSceneH = 0;
            gCryptoOnSceneTarget = false;
            gCryptoSampleBegun = false;
            gCryptoSamplesDeposited = 0;
        }
        gCryptoUniqueIds.store(0u, std::memory_order_relaxed);
        gCryptoOverflow.store(false, std::memory_order_relaxed);
        gCryptoMask.store(layer_mask & aov::kMaskCryptoAny, std::memory_order_release);
        hdr_tap::set_om_observer(&crypto_observe_om);
        wantDrawHooks.store(true, std::memory_order_release);
        if (hashesOk) {
            layoutRequested.store(true, std::memory_order_release);
            producerHideRequested.store(true, std::memory_order_release);
        }
        gCryptoArmed.store(true, std::memory_order_release);
    } else {
        gCryptoArmed.store(false, std::memory_order_release);
        gCryptoMask.store(0u, std::memory_order_release);
        if (!gHeroMatteArmed.load(std::memory_order_acquire))
            hdr_tap::set_om_observer(nullptr);
        std::lock_guard<std::mutex> lock(gCryptoMutex);
        gCryptoAccum.release();
        gCryptoRegistry.reset_session();
        if (!gHeroMatteArmed.load(std::memory_order_relaxed)) {
            set_crypto_scene_dsv_tex(nullptr);
            gCryptoSceneW = 0;
            gCryptoSceneH = 0;
            gCryptoOnSceneTarget = false;
        }
        gCryptoSampleBegun = false;
        gCryptoSamplesDeposited = 0;
    }
}

void crypto_observe_om(ID3D11DeviceContext* ctx,
                       unsigned num_views,
                       ID3D11RenderTargetView* const* rtvs,
                       ID3D11DepthStencilView* dsv) noexcept {
    if ((!gCryptoArmed.load(std::memory_order_relaxed) &&
         !gHeroMatteArmed.load(std::memory_order_relaxed)) ||
        !ctx || gCryptoInDraw)
        return;
    if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return;
    gCryptoImmediate.store(ctx, std::memory_order_relaxed);
    if (num_views == D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
        return;

    bool is_scene = false;
    bool is_hdr_forward = false;
    std::uint32_t w = 0, h = 0;
    ID3D11Texture2D* matched_dsv_tex = nullptr;
    ID3D11RenderTargetView* rtv0 = (rtvs && num_views > 0u) ? rtvs[0] : nullptr;
    unsigned active_rtvs = 0u;
    if (rtvs) {
        const unsigned limit = num_views > 8u ? 8u : num_views;
        for (unsigned i = 0u; i < limit; ++i) {
            if (rtvs[i])
                ++active_rtvs;
        }
    }

    if (rtv0 && dsv) {
        ID3D11Resource* res = nullptr;
        rtv0->GetResource(&res);
        if (res) {
            ID3D11Texture2D* tex = nullptr;
            if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D),
                                              reinterpret_cast<void**>(&tex))) &&
                tex) {
                D3D11_TEXTURE2D_DESC td{};
                tex->GetDesc(&td);
                // Source 2 renders Deadlock with hybrid deferred + forward passes sharing
                // the same main scene depth target (`scratchrendertarget_..._<W>x<H>_....vtex`):
                //  - Deferred G-buffer static world: 3-4 MRTs (e.g. R10G10B10A2_TYPELESS).
                //  - Forward opaque dynamic objects / heroes: 1 HDR RTV (R16G16B16A16 / R11G11B10).
                // Depth-only Z-prepass (0 RTVs) and single-RTV non-HDR prepass (1 RTV, fmt=23)
                // are excluded so Z-prepass shaders never overwrite or double-draw real materials.
                const bool hdr_fmt =
                    td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                    td.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS ||
                    td.Format == DXGI_FORMAT_R11G11B10_FLOAT;
                const bool gbuffer_mrt = (active_rtvs >= 3u);
                if ((hdr_fmt || gbuffer_mrt) && td.SampleDesc.Count == 1u && td.Width >= 320u &&
                    td.Height >= 180u) {
                    ID3D11Resource* dres = nullptr;
                    dsv->GetResource(&dres);
                    if (dres) {
                        ID3D11Texture2D* dtex = nullptr;
                        if (SUCCEEDED(dres->QueryInterface(__uuidof(ID3D11Texture2D),
                                                           reinterpret_cast<void**>(&dtex))) &&
                            dtex) {
                            D3D11_TEXTURE2D_DESC dd{};
                            dtex->GetDesc(&dd);
                            // Match Source 2's verified main scene depth target name
                            // (`scratchrendertarget_..._<W>x<H>_....vtex`) just like hdr_tap,
                            // rejecting unnamed post-FX / UI / volumetric DSVs.
                            char dname[160]{};
                            UINT dsz = sizeof(dname) - 1;
                            bool dsv_is_scene = false;
                            if (dd.Width == td.Width && dd.Height == td.Height &&
                                SUCCEEDED(dtex->GetPrivateData(WKPDID_D3DDebugObjectName, &dsz,
                                                               dname))) {
                                dname[sizeof(dname) - 1] = '\0';
                                constexpr char kPrefix[] = "scratchrendertarget_";
                                const std::size_t nlen = std::strlen(dname);
                                const std::size_t plen = sizeof(kPrefix) - 1;
                                if (nlen > plen + 5 && std::strncmp(dname, kPrefix, plen) == 0 &&
                                    std::strcmp(dname + nlen - 5, ".vtex") == 0) {
                                    char res_tag[48]{};
                                    std::snprintf(res_tag, sizeof(res_tag), "_%ux%u_", dd.Width,
                                                  dd.Height);
                                    dsv_is_scene = std::strstr(dname, res_tag) != nullptr;
                                }
                            }
                            if (dsv_is_scene) {
                                is_scene = true;
                                is_hdr_forward = hdr_fmt && !gbuffer_mrt && active_rtvs == 1u;
                                w = td.Width;
                                h = td.Height;
                                matched_dsv_tex = dtex;
                                dtex = nullptr;
                            }
                            if (dtex)
                                dtex->Release();
                        }
                        dres->Release();
                    }
                }
                tex->Release();
            }
            res->Release();
        }
    }

    struct DsvTexGuard {
        ID3D11Texture2D* tex = nullptr;
        ~DsvTexGuard() {
            if (tex)
                tex->Release();
        }
    } matched_dsv_guard{matched_dsv_tex};

    std::unique_lock<std::mutex> lock(gCryptoMutex, std::try_to_lock);
    if (!lock.owns_lock())
        return;
    if (is_scene) {
        if (gCryptoSceneDsvTex == nullptr || (w >= gCryptoSceneW && h >= gCryptoSceneH)) {
            set_crypto_scene_dsv_tex(matched_dsv_tex);
            gCryptoSceneW = w;
            gCryptoSceneH = h;
        }
        gCryptoOnSceneTarget = (matched_dsv_tex == gCryptoSceneDsvTex);
        gCryptoOnHdrTarget = gCryptoOnSceneTarget && is_hdr_forward;
    } else {
        gCryptoOnSceneTarget = false;
        gCryptoOnHdrTarget = false;
    }
}

namespace {

bool resolve_crypto_identity(ID3D11DeviceContext* c,
                             unsigned instances,
                             unsigned first,
                             ID3D11PixelShader* ps,
                             const std::vector<unsigned char>& ps_bytes,
                             std::string& hero_name,
                             std::string& object_name,
                             std::string& material_name,
                             std::uint32_t* out_hero_uid = nullptr) noexcept {
    try {
        if (out_hero_uid)
            *out_hero_uid = 0u;
        // Tier A: Material ID from PixelBytesKey DXBC MurmurHash3_32 (always available).
        if (!ps_bytes.empty()) {
            const std::uint32_t mhash = crypto::murmur3_32(ps_bytes.data(), ps_bytes.size(), 0u);
            material_name = "Mat/" + crypto::format_hash_8hex(mhash);
        } else {
            const auto ptr_low = static_cast<std::uint32_t>(
                reinterpret_cast<std::uintptr_t>(ps) & 0xFFFFFFFFu);
            material_name = "Mat/ps_" + crypto::format_hash_8hex(ptr_low);
        }
        hero_name.clear();
        object_name = "World/Map";

        // Tier B: Hero & Object ID via scenesystem producer hook + fingerprint verification.
        if (!hashesOk || !sceneBase || !producerInstalled || instances != 1u)
            return true;

        ID3D11InputLayout* layout = nullptr;
        c->IAGetInputLayout(&layout);
        if (!layout)
            return true;
        LayoutInfo info{};
        UINT size = sizeof(info);
        const bool have_layout =
            SUCCEEDED(layout->GetPrivateData(LayoutKey, &size, &info)) && size == sizeof(info);
        layout->Release();
        if (!have_layout || info.w[2] >= 32u)
            return true;

        const unsigned slot = static_cast<unsigned>(info.w[2]);
        ID3D11Buffer* vb = nullptr;
        UINT stride = 0, offset = 0;
        c->IAGetVertexBuffers(slot, 1u, &vb, &stride, &offset);
        const auto identity = buffer(sceneLayout.ids);
        const bool is_identity = vb && identity && reinterpret_cast<std::uintptr_t>(vb) == identity;
        if (vb)
            vb->Release();
        if (!is_identity)
            return true;

        unsigned index = 0;
        if (!hide_instance_index(instances, stride, offset, info.w[4], first, HideSlots, index))
            return true;

        const auto& cs = cryptoSlots[index];
        const std::uint64_t fo = cs.frame_owner.load(std::memory_order_acquire);
        const std::uint32_t slot_frame = static_cast<std::uint32_t>(fo >> 32);
        const std::uint32_t owner = static_cast<std::uint32_t>(fo & 0xFFFFFFFFu);
        const std::uint32_t now_frame = frame();
        if (now_frame < slot_frame || (now_frame - slot_frame) > 4u)
            return true;

        const std::uint64_t stored_fp = cs.fingerprint.load(std::memory_order_relaxed);
        if (stored_fp != 0u) {
            std::uint32_t record[8]{};
            if (scene_instance_record(index, record) && hide_record_fingerprint(record) != stored_fp)
                return true;
        }
        const std::uintptr_t scene_obj = cs.scene_obj.load(std::memory_order_relaxed);

        // 1. Check Stage sandbox placed actors/props by exact CSceneObject* pointer.
        if (scene_obj != 0u) {
            std::lock_guard<std::mutex> lock(stageMapMutex);
            for (std::size_t i = 0; i < stageMapCount; ++i) {
                if (stageMap[i].scene_object == scene_obj) {
                    const char* label = stageMap[i].name[0] ? stageMap[i].name : "Actor";
                    object_name = std::string("Stage/") + label + "#" +
                                  std::to_string(stageMap[i].uid);
                    if (stageMap[i].is_character) {
                        hero_name = object_name;
                        if (out_hero_uid)
                            *out_hero_uid = stageMap[i].uid;
                    }
                    return true;
                }
            }
        }

        // 2. Check Replay/Stage entity handles.
        if (owner == 0u || owner == scene_sandbox::kNoOwner) {
            object_name = "World/Map";
            return true;
        }
        // C4: Key HandleGenerationTracker by 14-bit entity slot (ent_idx) and use
        // full 32-bit CHandle `owner` (slot + Source 2 serial) as the stable
        // identity fingerprint. Multiple CSceneObjects belonging to the same hero
        // (body, weapon, cosmetics) share `owner` -> single stable ID; a recycled
        // entity slot has a new serial -> bumps `_gN` cleanly.
        const std::uint32_t ent_idx = owner & 0x3FFFu;
        const std::uint64_t identity_fp = static_cast<std::uint64_t>(owner);
        bool is_hero =
            (owner == kPlayerParticleOwner || owner == scene_sandbox::kSandboxPlayersOwner ||
             owner_is_player(owner, scene_obj));
        if (!is_hero) {
            if (const auto resolver = entityHandleResolverFn.load(std::memory_order_acquire)) {
                const std::uintptr_t ent = resolver(owner);
                if (ent >= 0x10000 && class_name_contains(ent, "CitadelPlayerPawn")) {
                    is_hero = true;
                }
            }
        }
        if (is_hero) {
            const std::string base = "Hero/Player#" + std::to_string(ent_idx);
            const std::string qualified =
                gCryptoRegistry.handles().qualify_name(base, ent_idx, identity_fp);
            hero_name = qualified;
            object_name = qualified;
            // Exclude player particles/ribbons from hero-relight matte so translucent
            // ability trails never receive screen-space hero relighting.
            if (out_hero_uid && owner != kPlayerParticleOwner)
                *out_hero_uid = 0x80000000u | (ent_idx & 0x3FFFu);
        } else {
            const std::string base = "NPC/Entity#" + std::to_string(ent_idx);
            object_name = gCryptoRegistry.handles().qualify_name(base, ent_idx, identity_fp);
        }
        return true;
    } catch (...) {
        return false;
    }
}

struct CryptoReentrancyGuard {
    bool prev;
    CryptoReentrancyGuard() noexcept : prev(gCryptoInDraw) { gCryptoInDraw = true; }
    ~CryptoReentrancyGuard() noexcept { gCryptoInDraw = prev; }
};

bool is_opaque_depth_tested_draw(ID3D11DeviceContext* c) noexcept {
    // Source 2's main opaque 3D pass draws onto the HDR scene target using Z-prepass
    // depth EQUAL (`DepthEnable=1, DepthFunc=EQUAL`) with premultiplied-over blend
    // (`BlendEnable=1, Src=ONE, Dst=INV_SRC_ALPHA`); skybox uses `BlendEnable=0` with
    // `GREATER_EQUAL`. Reject darken decals (`ZERO, SRC_COLOR`), additive glows,
    // translucent non-writing passes (`GREATER_EQUAL` + `dwr=0` + `BlendEnable=1`),
    // and depth-disabled fullscreen passes so they never pollute manifests or wipe id_rtv_.
    ID3D11DepthStencilState* ds = nullptr;
    UINT sref = 0;
    c->OMGetDepthStencilState(&ds, &sref);
    bool depth_ok = true;
    bool depth_exact_or_write = true;
    if (ds) {
        D3D11_DEPTH_STENCIL_DESC dsd{};
        ds->GetDesc(&dsd);
        depth_ok = dsd.DepthEnable != FALSE &&
                   dsd.DepthFunc != D3D11_COMPARISON_ALWAYS &&
                   dsd.DepthFunc != D3D11_COMPARISON_NEVER;
        depth_exact_or_write =
            (dsd.DepthFunc == D3D11_COMPARISON_EQUAL) ||
            (dsd.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL);
        ds->Release();
    }
    if (!depth_ok || !depth_exact_or_write)
        return false;

    ID3D11BlendState* blend = nullptr;
    float bf[4]{};
    UINT sm = 0;
    c->OMGetBlendState(&blend, bf, &sm);
    bool blend_ok = true;
    if (blend) {
        D3D11_BLEND_DESC bd{};
        blend->GetDesc(&bd);
        const auto& rt0 = bd.RenderTarget[0];
        if (rt0.BlendEnable != FALSE) {
            const bool premul_over =
                rt0.SrcBlend == D3D11_BLEND_ONE &&
                rt0.DestBlend == D3D11_BLEND_INV_SRC_ALPHA &&
                rt0.BlendOp == D3D11_BLEND_OP_ADD;
            blend_ok = premul_over;
        }
        blend->Release();
    }
    return blend_ok;
}

template <class Fn>
void crypto_emit_draw_impl(ID3D11DeviceContext* c,
                           unsigned instances,
                           unsigned first,
                           Fn&& reissue_draw) noexcept {
    const bool want_crypto = gCryptoArmed.load(std::memory_order_relaxed);
    const bool want_hero_matte = gHeroMatteArmed.load(std::memory_order_relaxed);
    if ((!want_crypto && !want_hero_matte) || !c || gCryptoInDraw)
        return;
    if (c->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return;

    std::unique_lock<std::mutex> lock(gCryptoMutex, std::try_to_lock);
    if (!lock.owns_lock() || !gCryptoOnSceneTarget || gCryptoSceneW == 0u || gCryptoSceneH == 0u)
        return;
    const bool run_crypto = want_crypto && !gCryptoRegistry.overflow();
    if (!run_crypto && !want_hero_matte)
        return;

    CryptoReentrancyGuard reentrancy_guard;
    if (!is_opaque_depth_tested_draw(c))
        return;
    ID3D11Device* device = nullptr;
    c->GetDevice(&device);
    if (!device)
        return;

    ID3D11PixelShader* ps = nullptr;
    try {
        std::vector<unsigned char> ps_bytes;
        std::string hero_name, object_name, material_name;
        std::uint32_t hero_uid = 0u;
        bool identity_resolved = false;

        if (run_crypto) {
            if (!gCryptoAccum.ready() || gCryptoAccum.width() != gCryptoSceneW ||
                gCryptoAccum.height() != gCryptoSceneH) {
                if (!gCryptoAccum.prepare(device, gCryptoSceneW, gCryptoSceneH)) {
                    goto hero_matte_pass;
                }
                gCryptoSampleBegun = false;
            }
            if (!gCryptoSampleBegun) {
                gCryptoAccum.begin_sample(c);
                gCryptoSampleBegun = true;
            }
            c->PSGetShader(&ps, nullptr, nullptr);

            static constexpr GUID CryptoPsMetaKey = {
                0x91e4c2a7u, 0x6b3du, 0x4f08u, {0xa2, 0x51, 0x7c, 0x90, 0x3e, 0x11, 0xd4, 0x6b}};
            struct CryptoPsMeta {
                std::uint32_t material_hash;
                std::uint32_t has_dxbc;
                std::uint64_t content_tag;
            };
            CryptoPsMeta ps_meta{};
            bool have_meta = false;
            if (ps) {
                UINT msz = sizeof(ps_meta);
                if (SUCCEEDED(ps->GetPrivateData(CryptoPsMetaKey, &msz, &ps_meta)) &&
                    msz == sizeof(ps_meta)) {
                    have_meta = true;
                }
            }
            if (ps && (!have_meta || !gCryptoAccum.has_cached_ps(ps, ps_meta.content_tag))) {
                UINT sz = 0;
                if (SUCCEEDED(ps->GetPrivateData(PixelBytesKey, &sz, nullptr)) && sz >= 36u &&
                    sz <= 1024u * 1024u) {
                    ps_bytes.resize(sz);
                    if (FAILED(ps->GetPrivateData(PixelBytesKey, &sz, ps_bytes.data())))
                        ps_bytes.clear();
                }
                if (!have_meta) {
                    if (!ps_bytes.empty()) {
                        ps_meta.material_hash =
                            crypto::murmur3_32(ps_bytes.data(), ps_bytes.size(), 0u);
                        ps_meta.has_dxbc = 1u;
                        ps_meta.content_tag =
                            (static_cast<std::uint64_t>(ps_meta.material_hash) << 32) |
                            static_cast<std::uint64_t>(ps_bytes.size());
                    } else {
                        ps_meta.material_hash = static_cast<std::uint32_t>(
                            reinterpret_cast<std::uintptr_t>(ps) & 0xFFFFFFFFu);
                        ps_meta.has_dxbc = 0u;
                        ps_meta.content_tag = reinterpret_cast<std::uintptr_t>(ps);
                    }
                    ps->SetPrivateData(CryptoPsMetaKey, sizeof(ps_meta), &ps_meta);
                    have_meta = true;
                }
            }

            resolve_crypto_identity(c, instances, first, ps, ps_bytes, hero_name, object_name,
                                    material_name, &hero_uid);
            identity_resolved = true;
            if (have_meta) {
                material_name = (ps_meta.has_dxbc ? "Mat/" : "Mat/ps_") +
                                crypto::format_hash_8hex(ps_meta.material_hash);
            }

            const std::uint32_t uid =
                gCryptoRegistry.register_triple(hero_name, object_name, material_name);
            gCryptoUniqueIds.store(gCryptoRegistry.unique_count(), std::memory_order_relaxed);
            if (gCryptoRegistry.overflow()) {
                gCryptoOverflow.store(true, std::memory_order_release);
            } else if (uid != 0u) {
                crypto_dx11::DrawStateGuard guard;
                if (gCryptoAccum.bind_draw(device, c, uid, 1.0f, ps,
                                           ps_bytes.empty() ? nullptr : ps_bytes.data(),
                                           ps_bytes.size(), guard, ps_meta.content_tag)) {
                    reissue_draw();
                }
                guard.restore();
            }
        }

    hero_matte_pass:
        if (want_hero_matte && gCryptoOnHdrTarget && instances > 0u) {
            if (!identity_resolved) {
                resolve_crypto_identity(c, instances, first, ps, ps_bytes, hero_name, object_name,
                                        material_name, &hero_uid);
            }
            if (hero_uid != 0u && gHeroMatte.prepare(device, gCryptoSceneW, gCryptoSceneH)) {
                gHeroMatte.idle_frames = 0;
                if (!gHeroMatte.cleared_this_frame) {
                    const float z[4] = {0.f, 0.f, 0.f, 0.f};
                    c->ClearRenderTargetView(gHeroMatte.rtv, z);
                    gHeroMatte.slot_count = 0;
                    gHeroMatte.cleared_this_frame = true;
                }
                const std::uint8_t slot_id = gHeroMatte.slot_for(hero_uid);
                if (slot_id != 0u) {
                    crypto_dx11::DrawStateGuard guard;
                    guard.ctx = c;
                    guard.has_om_uav = false;
                    guard.uav_start = 8u;
                    c->OMGetRenderTargetsAndUnorderedAccessViews(
                        8u, guard.prev_rtvs, &guard.prev_dsv, 0u, 8u, guard.prev_uavs);
                    unsigned highest_rtv = 0u;
                    for (unsigned ui = 0u; ui < 8u; ++ui) {
                        if (guard.prev_rtvs[ui])
                            highest_rtv = ui + 1u;
                        if (guard.prev_uavs[ui] && !guard.has_om_uav) {
                            guard.has_om_uav = true;
                            guard.uav_start = ui;
                        }
                    }
                    if (guard.has_om_uav && guard.uav_start < highest_rtv)
                        guard.uav_start = highest_rtv;
                    c->OMGetDepthStencilState(&guard.prev_ds, &guard.prev_stencil_ref);
                    c->OMGetBlendState(&guard.prev_blend, guard.prev_blend_factor,
                                       &guard.prev_sample_mask);
                    c->PSGetShader(&guard.prev_ps, nullptr, nullptr);
                    guard.capture_ps_cb(c, 13u);
                    guard.active = true;

                    bool eligible = (guard.prev_dsv != nullptr);
                    ID3D11DepthStencilState* use_ds = gHeroMatte.dss_equal;
                    if (eligible && guard.prev_ds) {
                        D3D11_DEPTH_STENCIL_DESC dsd{};
                        guard.prev_ds->GetDesc(&dsd);
                        const bool is_z_equal = (dsd.DepthFunc == D3D11_COMPARISON_EQUAL);
                        const bool is_depth_write =
                            (dsd.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL);
                        if (!dsd.DepthEnable || dsd.DepthFunc == D3D11_COMPARISON_ALWAYS ||
                            dsd.DepthFunc == D3D11_COMPARISON_NEVER ||
                            (!is_z_equal && !is_depth_write)) {
                            eligible = false;
                        } else if (is_z_equal) {
                            use_ds = gHeroMatte.dss_equal;
                        } else if (dsd.DepthFunc == D3D11_COMPARISON_LESS ||
                                   dsd.DepthFunc == D3D11_COMPARISON_LESS_EQUAL) {
                            use_ds = gHeroMatte.dss_less_eq;
                        } else {
                            use_ds = gHeroMatte.dss_greater_eq;
                        }
                    }
                    if (eligible && guard.prev_blend) {
                        D3D11_BLEND_DESC bd{};
                        guard.prev_blend->GetDesc(&bd);
                        const auto& rt0 = bd.RenderTarget[0];
                        if (rt0.BlendEnable != FALSE) {
                            const bool premul_over =
                                rt0.SrcBlend == D3D11_BLEND_ONE &&
                                rt0.DestBlend == D3D11_BLEND_INV_SRC_ALPHA &&
                                rt0.BlendOp == D3D11_BLEND_OP_ADD;
                            if (!premul_over || use_ds != gHeroMatte.dss_equal)
                                eligible = false;
                        }
                    }
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (eligible &&
                        SUCCEEDED(c->Map(gHeroMatte.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                        const std::uint32_t vals[4] = {slot_id, 0u, 0u, 0u};
                        std::memcpy(mapped.pData, vals, sizeof(vals));
                        c->Unmap(gHeroMatte.cb, 0);
                        ID3D11RenderTargetView* rtvs[1] = {gHeroMatte.rtv};
                        c->OMSetRenderTargets(1, rtvs, guard.prev_dsv);
                        c->OMSetBlendState(gHeroMatte.blend, nullptr, 0xFFFFFFFFu);
                        c->OMSetDepthStencilState(use_ds, guard.prev_stencil_ref);
                        c->PSSetShader(gHeroMatte.ps, nullptr, 0);
                        ID3D11Buffer* cbs[1] = {gHeroMatte.cb};
                        c->PSSetConstantBuffers(13u, 1u, cbs);
                        reissue_draw();
                    }
                    guard.restore();
                }
            }
        }
    } catch (...) {
    }

    if (ps)
        ps->Release();
    device->Release();
}

}  // namespace

void crypto_after_draw_indexed(ID3D11DeviceContext* c, unsigned n, unsigned start, int base,
                               DrawIndexedOrig orig) noexcept {
    crypto_emit_draw_impl(c, 1u, 0u, [&] { orig(c, n, start, base); });
}

bool crypto_in_draw() noexcept {
    return gCryptoInDraw;
}

void crypto_after_draw(ID3D11DeviceContext* c, unsigned n, unsigned start,
                       DrawOrig orig) noexcept {
    crypto_emit_draw_impl(c, 1u, 0u, [&] { orig(c, n, start); });
}

void crypto_after_draw_indexed_instanced(ID3D11DeviceContext* c, unsigned n, unsigned instances,
                                         unsigned start, int base, unsigned first,
                                         IndexedOriginal orig) noexcept {
    crypto_emit_draw_impl(c, instances, first,
                          [&] { orig(c, n, instances, start, base, first); });
}

void crypto_after_draw_instanced(ID3D11DeviceContext* c, unsigned n, unsigned instances,
                                 unsigned start, unsigned first,
                                 DrawInstancedOrig orig) noexcept {
    crypto_emit_draw_impl(c, instances, first, [&] { orig(c, n, instances, start, first); });
}

void crypto_after_draw_indirect(ID3D11DeviceContext* c, CryptoReissueFn reissue,
                                void* user) noexcept {
    if (!reissue)
        return;
    crypto_emit_draw_impl(c, 0u, 0u, [&] { reissue(user); });
}

bool crypto_deposit_sample(ID3D11Device* device, ID3D11DeviceContext* immediate,
                           float sample_weight, bool first_sample) noexcept {
    if (!gCryptoArmed.load(std::memory_order_acquire) || !device || !immediate)
        return false;
    std::lock_guard<std::mutex> lock(gCryptoMutex);
    // Suppress OMSetRenderTargets hook re-entry into crypto_observe_om while we hold
    // gCryptoMutex and unbind/restore render targets inside CsStateGuard.
    CryptoReentrancyGuard reentrancy_guard;
    set_crypto_scene_dsv_tex(nullptr);
    gCryptoOnSceneTarget = false;
    if (first_sample) {
        gCryptoSamplesDeposited = 0u;
    }
    if (!gCryptoAccum.ready()) {
        gCryptoSampleBegun = false;
        return false;
    }
    // C5: Clear the Rank-6 GPU accumulator on first_sample here at Present so
    // closed-shutter/pre-play draws or voided frames never leak into sample 0.
    if (first_sample) {
        if (!gCryptoAccum.begin_frame(immediate)) {
            gCryptoSampleBegun = false;
            return false;
        }
    }
    if (!gCryptoSampleBegun) {
        // Valid all-sky / zero-draw sub-sample: contributes 0 ID coverage.
        ++gCryptoSamplesDeposited;
        return true;
    }
    const bool ok = gCryptoAccum.deposit_sample(immediate, sample_weight);
    gCryptoSampleBegun = false;
    if (ok)
        ++gCryptoSamplesDeposited;
    return ok;
}

void crypto_end_frame() noexcept {
    std::lock_guard<std::mutex> lock(gCryptoMutex);
    gCryptoSampleBegun = false;
    set_crypto_scene_dsv_tex(nullptr);
    gCryptoOnSceneTarget = false;
}

bool crypto_resolve_frame(ID3D11Device* device, ID3D11DeviceContext* immediate,
                          std::uint32_t layer_mask, float total_weight,
                          crypto::CapturedFrame& out) noexcept {
    out = {};
    if (!gCryptoArmed.load(std::memory_order_acquire) || !device || !immediate)
        return false;
    std::lock_guard<std::mutex> lock(gCryptoMutex);
    CryptoReentrancyGuard reentrancy_guard;
    out.width = gCryptoAccum.width();
    out.height = gCryptoAccum.height();
    out.unique_ids = gCryptoRegistry.unique_count();
    out.samples_deposited = gCryptoSamplesDeposited;
    out.overflow = gCryptoRegistry.overflow();
    gCryptoUniqueIds.store(out.unique_ids, std::memory_order_relaxed);
    gCryptoOverflow.store(out.overflow, std::memory_order_release);

    bool ok = false;
    try {
        if (!out.overflow && gCryptoAccum.ready() && gCryptoSamplesDeposited > 0u) {
            struct LayerReq {
                std::uint32_t bit;
                crypto::LayerKind kind;
            };
            const LayerReq reqs[3] = {
                {aov::kMaskCryptoHero, crypto::LayerKind::Hero},
                {aov::kMaskCryptoObject, crypto::LayerKind::Object},
                {aov::kMaskCryptoMaterial, crypto::LayerKind::Material},
            };
            ok = true;
            for (const auto& req : reqs) {
                if ((layer_mask & req.bit) == 0u)
                    continue;
                crypto::LayerFrame lf{};
                const auto lut = gCryptoRegistry.build_uid_lut(req.kind);
                if (!gCryptoAccum.resolve_layer(immediate, req.kind, lut, total_weight, lf)) {
                    ok = false;
                    break;
                }
                lf.manifest_json = gCryptoRegistry.build_manifest_json(req.kind);
                lf.metadata = gCryptoRegistry.build_exr_metadata(req.kind);
                out.layers.push_back(std::move(lf));
            }
            if (out.layers.empty())
                ok = false;
        }
    } catch (...) {
        ok = false;
    }

    // Reset per-frame registry & accumulator counters (keeps session HandleGenerationTracker!).
    gCryptoRegistry.reset_frame();
    gCryptoSamplesDeposited = 0u;
    gCryptoSampleBegun = false;
    set_crypto_scene_dsv_tex(nullptr);
    gCryptoOnSceneTarget = false;
    return ok && !out.overflow;
}

void crypto_reset_resources() noexcept {
    std::lock_guard<std::mutex> lock(gCryptoMutex);
    gCryptoAccum.release();
    set_crypto_scene_dsv_tex(nullptr);
    gCryptoSceneW = 0;
    gCryptoSceneH = 0;
    gCryptoOnSceneTarget = false;
    gCryptoSampleBegun = false;
    gCryptoSamplesDeposited = 0;
}

void crypto_status(std::uint32_t& unique_ids, bool& overflow) noexcept {
    unique_ids = gCryptoUniqueIds.load(std::memory_order_relaxed);
    overflow = gCryptoOverflow.load(std::memory_order_acquire);
}

bool hero_matte_is_armed() noexcept {
    return gHeroMatteArmed.load(std::memory_order_relaxed);
}

void hero_matte_set_armed(bool enable) noexcept {
    if (enable) {
        hdr_tap::set_om_observer(&crypto_observe_om);
        wantDrawHooks.store(true, std::memory_order_release);
        if (hashesOk) {
            layoutRequested.store(true, std::memory_order_release);
            producerHideRequested.store(true, std::memory_order_release);
        }
        gHeroMatteArmed.store(true, std::memory_order_release);
    } else {
        gHeroMatteArmed.store(false, std::memory_order_release);
        if (!gCryptoArmed.load(std::memory_order_acquire))
            hdr_tap::set_om_observer(nullptr);
        std::lock_guard<std::mutex> lock(gCryptoMutex);
        gHeroMatte.cleared_this_frame = false;
        if (gHeroMatte.tex && ++gHeroMatte.idle_frames >= 120u)
            gHeroMatte.release();
        if (!gCryptoArmed.load(std::memory_order_relaxed)) {
            set_crypto_scene_dsv_tex(nullptr);
            gCryptoSceneW = 0;
            gCryptoSceneH = 0;
            gCryptoOnSceneTarget = false;
            gCryptoOnHdrTarget = false;
        }
    }
}

ID3D11ShaderResourceView* hero_matte_srv(std::uint32_t& width, std::uint32_t& height) noexcept {
    std::lock_guard<std::mutex> lock(gCryptoMutex);
    if (!gHeroMatte.srv || !gHeroMatte.cleared_this_frame) {
        width = 0;
        height = 0;
        return nullptr;
    }
    width = gHeroMatte.width;
    height = gHeroMatte.height;
    return gHeroMatte.srv;
}

std::uint8_t hero_matte_slot_for_uid(std::uint32_t target_uid) noexcept {
    std::lock_guard<std::mutex> lock(gCryptoMutex);
    return gHeroMatte.find_slot(target_uid);
}

void hero_matte_end_frame() noexcept {
    std::lock_guard<std::mutex> lock(gCryptoMutex);
    gHeroMatte.cleared_this_frame = false;
    if (!gCryptoArmed.load(std::memory_order_relaxed)) {
        set_crypto_scene_dsv_tex(nullptr);
        gCryptoOnSceneTarget = false;
        gCryptoOnHdrTarget = false;
    }
}

void hero_matte_reset_resources() noexcept {
    std::lock_guard<std::mutex> lock(gCryptoMutex);
    gHeroMatte.release();
    if (!gCryptoArmed.load(std::memory_order_relaxed)) {
        set_crypto_scene_dsv_tex(nullptr);
        gCryptoSceneW = 0;
        gCryptoSceneH = 0;
        gCryptoOnSceneTarget = false;
        gCryptoOnHdrTarget = false;
    }
}
}
