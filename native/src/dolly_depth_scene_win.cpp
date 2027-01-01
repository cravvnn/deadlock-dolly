#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11_1.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>
#include "dolly_depth_scene.hpp"

namespace dolly::depth {
namespace {
template <class T> struct Com {
    T* p = nullptr;
    ~Com() { reset(); }
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    void reset(T* value = nullptr) noexcept {
        if (p)
            p->Release();
        p = value;
    }
};
constexpr std::size_t kBindings = 14, kMaxEvents = 256, kMaxContexts = 64;
const GUID kCommandData = {
    0x421d0f73, 0xbd87, 0x4eda, {0xa1, 0x79, 0x55, 0x0c, 0x94, 0x4c, 0x1b, 0x4e}};
const GUID kCommandType = {
    0x2c1e2256, 0x1747, 0x49e6, {0x87, 0x05, 0x5b, 0x2a, 0x6c, 0x0d, 0xae, 0xa9}};
std::atomic<std::uint64_t> next_epoch{0};
std::atomic<std::uint64_t> gDrawCalls{0}, gMatchedDraws{0};
std::atomic<std::uint64_t> gBufferUploadGen{1};
std::atomic<bool> gHooksInstalled{false};
std::atomic<std::uint32_t> gLastResult{1};
enum class EventKind : std::uint32_t { none = 0, ready, clear, incompatible, uncalibrated };
std::atomic<std::uint32_t> gLastEvent{0}, gConsumedEvent{0}, gConsumedTargets{0};
const char* event_kind_name(std::uint32_t value) noexcept {
    switch (static_cast<EventKind>(value)) {
    case EventKind::ready: return "ready";
    case EventKind::clear: return "clear";
    case EventKind::incompatible: return "incompatible";
    case EventKind::uncalibrated: return "uncalibrated";
    case EventKind::none: return "none";
    }
    return "none";
}
std::mutex gDiagnosticMutex;
char gLastRejected[160]{}, gConsumedRejected[160]{};
char gFamilySeen[160]{};
std::uint32_t gFamilyWidth = 0, gFamilyHeight = 0;
std::uint64_t gFamilyDraws = 0;
std::atomic<std::uint32_t> gRecordingWidth{0}, gRecordingHeight{0};
std::atomic<std::uint32_t> gSceneWidth{0}, gSceneHeight{0};
std::mutex gFailureMutex;
char gLastFailure[160]{}, gConsumedFailure[160]{};
void note_failure(const char* reason) noexcept {
    std::unique_lock<std::mutex> lock(gFailureMutex, std::try_to_lock);
    if (lock.owns_lock())
        std::snprintf(gLastFailure, sizeof(gLastFailure), "%s", reason);
}
const char* comparison_name(D3D11_COMPARISON_FUNC value) noexcept {
    switch (value) {
    case D3D11_COMPARISON_NEVER: return "NEVER";
    case D3D11_COMPARISON_LESS: return "LESS";
    case D3D11_COMPARISON_EQUAL: return "EQUAL";
    case D3D11_COMPARISON_LESS_EQUAL: return "LESS_EQUAL";
    case D3D11_COMPARISON_GREATER: return "GREATER";
    case D3D11_COMPARISON_NOT_EQUAL: return "NOT_EQUAL";
    case D3D11_COMPARISON_GREATER_EQUAL: return "GREATER_EQUAL";
    case D3D11_COMPARISON_ALWAYS: return "ALWAYS";
    }
    return "unknown";
}
const char* scene_result_name(SceneResult result) noexcept {
    switch (result) {
    case SceneResult::ready: return "ready";
    case SceneResult::missing: return "missing";
    case SceneResult::cleared: return "cleared";
    case SceneResult::ambiguous: return "ambiguous";
    case SceneResult::incompatible_view: return "incompatible";
    case SceneResult::untracked_commands: return "untracked";
    case SceneResult::failed: return "failed";
    }
    return "unknown";
}
bool scene_name_matches(const char* name, std::uint32_t width, std::uint32_t height) noexcept {
    constexpr char prefix[] = "scratchrendertarget_";
    if (!name)
        return false;
    const auto length = std::strlen(name);
    const auto prefix_length = sizeof(prefix) - 1;
    if (length <= prefix_length + 5 || std::strncmp(name, prefix, prefix_length) != 0 ||
        std::strcmp(name + length - 5, ".vtex") != 0)
        return false;
    char resolution[48]{};
    std::snprintf(resolution, sizeof(resolution), "_%ux%u_", width, height);
    return std::strstr(name, resolution) != nullptr;
}
bool scene_family_name(const char* name) noexcept {
    constexpr char prefix[] = "scratchrendertarget_";
    if (!name)
        return false;
    const auto length = std::strlen(name);
    const auto prefix_length = sizeof(prefix) - 1;
    return length > prefix_length + 5 && std::strncmp(name, prefix, prefix_length) == 0 &&
           std::strcmp(name + length - 5, ".vtex") == 0;
}
bool reject_name(const char* name) noexcept {
    if (name) {
        std::unique_lock<std::mutex> lock(gDiagnosticMutex, std::try_to_lock);
        if (lock.owns_lock())
            std::snprintf(gLastRejected, sizeof(gLastRejected), "%s", name);
    }
    return false;
}
void note_family(const char* name, std::uint32_t width, std::uint32_t height) noexcept {
    std::unique_lock<std::mutex> lock(gDiagnosticMutex, std::try_to_lock);
    if (!lock.owns_lock())
        return;
    std::snprintf(gFamilySeen, sizeof(gFamilySeen), "%s", name ? name : "");
    gFamilyWidth = width;
    gFamilyHeight = height;
    ++gFamilyDraws;
}
}

struct SceneResources {
    Com<ID3D11Texture2D> depth;
    std::uint32_t width = 0, height = 0;
    DepthViewportRect viewport{};
    std::array<Com<ID3D11Buffer>, kBindings> buffers;
    std::array<std::uint32_t, kBindings> sizes{};
    std::array<Com<ID3D11Buffer>, kBindings> source_buffers;
    std::array<std::uintptr_t, kBindings> source_keys{};
    std::array<std::uint32_t, kBindings> source_offsets{};
    std::array<std::uint64_t, kBindings> source_gens{};
    std::size_t count = 0;

    void release_source_refs() noexcept {
        for (auto& src : source_buffers)
            src.reset();
    }
};

namespace {
// Copy distinct preserved CB staging snapshots from `older` into `dst` behind
// `dst`'s own newest snapshots, up to kBindings. Never mutates `older`.
void merge_preserved_calibration(SceneResources& dst, const SceneResources& older) noexcept {
    for (std::size_t k = 0; k < older.count && dst.count < kBindings; ++k) {
        if (!older.buffers[k].p || !older.sizes[k])
            continue;
        bool exists = false;
        for (std::size_t j = 0; j < dst.count; ++j) {
            if (dst.buffers[j].p == older.buffers[k].p ||
                (older.source_keys[k] != 0 && dst.source_keys[j] == older.source_keys[k] &&
                 dst.source_offsets[j] == older.source_offsets[k])) {
                exists = true;
                break;
            }
        }
        if (exists)
            continue;
        const std::size_t slot = dst.count++;
        dst.buffers[slot].reset(older.buffers[k].p);
        older.buffers[k].p->AddRef();
        dst.sizes[slot] = older.sizes[k];
        dst.source_buffers[slot].reset(older.source_buffers[k].p);
        if (older.source_buffers[k].p)
            older.source_buffers[k].p->AddRef();
        dst.source_keys[slot] = older.source_keys[k];
        dst.source_offsets[slot] = older.source_offsets[k];
        dst.source_gens[slot] = older.source_gens[k];
    }
}

std::shared_ptr<SceneResources> clone_scene_resources(const SceneResources& src) {
    auto copy = std::make_shared<SceneResources>();
    copy->depth.reset(src.depth.p);
    if (src.depth.p)
        src.depth.p->AddRef();
    copy->width = src.width;
    copy->height = src.height;
    copy->viewport = src.viewport;
    copy->count = src.count;
    for (std::size_t i = 0; i < src.count; ++i) {
        copy->buffers[i].reset(src.buffers[i].p);
        if (src.buffers[i].p)
            src.buffers[i].p->AddRef();
        copy->sizes[i] = src.sizes[i];
        copy->source_keys[i] = src.source_keys[i];
        copy->source_offsets[i] = src.source_offsets[i];
        copy->source_gens[i] = src.source_gens[i];
    }
    return copy;
}
}
ID3D11Texture2D* SceneFrame::texture() const noexcept {
    return depth_override ? depth_override : (resources ? resources->depth.p : nullptr);
}
std::size_t SceneFrame::calibration(ProjectionBuffer* output, std::size_t capacity) const noexcept {
    if (!resources || !output || capacity < resources->count)
        return 0;
    for (std::size_t i = 0; i < resources->count; ++i)
        output[i] = {resources->buffers[i].p, 0, resources->sizes[i]};
    return resources->count;
}

namespace {
struct Event {
    bool clear = false;
    std::shared_ptr<SceneResources> source;
    bool incompatible_view = false;
    bool uncalibrated = false;
    bool depth_upscale_blit = false;
};
// Keep the observation list as a compact state history instead of an append
// log. Alternating scene targets otherwise overflow the per-frame budget and
// force the oldest transitions out, which can misreport a frame. A new state
// for one target supersedes the older states it overwrites:
//   ready        rewrites the target, so it replaces every earlier event;
//   incompatible keeps an earlier ready (ready -> incompatible matters);
//   uncalibrated keeps an earlier ready (the frame's projection still maps);
//   upscale_blit keeps an earlier ready sub-rect (ready -> upscale promotes it);
//   clear        keeps an earlier ready/incompatible and only drops older clears.
void append_event(std::vector<Event>& events, Event event) {
    if (event.source) {
        const auto* target = event.source->depth.p;
        bool keep_prior_viewport_mismatch = false;
        if (!event.clear && !event.incompatible_view && !event.uncalibrated &&
            !event.depth_upscale_blit) {
            for (auto it = events.rbegin(); it != events.rend(); ++it) {
                if (!it->source || it->source->depth.p != target || it->uncalibrated)
                    continue;
                if (it->clear)
                    break;
                if (it->incompatible_view || it->depth_upscale_blit ||
                    it->source->viewport != event.source->viewport) {
                    keep_prior_viewport_mismatch = true;
                } else if (it->source.get() != event.source.get()) {
                    // Carry forward earlier PerView CBs across interleaved depth
                    // targets on the same context before compacting the older
                    // same-viewport ready event.
                    merge_preserved_calibration(*event.source, *it->source);
                }
                break;
            }
        }
        if (!keep_prior_viewport_mismatch) {
            events.erase(std::remove_if(events.begin(), events.end(),
                                        [&](const Event& existing) {
                                            if (!existing.source || existing.source->depth.p != target)
                                                return false;
                                            if (event.clear)
                                                return existing.clear;
                                            if (event.incompatible_view)
                                                return existing.incompatible_view;
                                            if (event.uncalibrated)
                                                return existing.uncalibrated;
                                            if (event.depth_upscale_blit)
                                                return false;
                                            return true;
                                        }),
                         events.end());
        }
    }
    if (events.size() >= kMaxEvents) {
        note_failure("event budget");
        events.erase(events.begin());
    }
    events.push_back(std::move(event));
}
struct CommandData {
    std::uint64_t epoch = 0;
    std::vector<Event> events;
};
struct CommandInterface : IUnknown {
    virtual const CommandData& data() const noexcept = 0;
};
class CommandHolder final : public CommandInterface {
    std::atomic<ULONG> refs{1};
    CommandData value;

public:
    explicit CommandHolder(CommandData data) : value(std::move(data)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id != __uuidof(IUnknown) && id != kCommandType)
            return E_NOINTERFACE;
        *out = static_cast<CommandInterface*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto left = --refs;
        if (!left)
            delete this;
        return left;
    }
    const CommandData& data() const noexcept override { return value; }
};
}

struct SceneTracker::Impl {
    Com<ID3D11Device> device;
    ID3D11DeviceContext* immediate_ptr = nullptr;
    std::atomic<ID3D11DepthStencilView*> imm_rejected_dsv{nullptr};
    std::uint32_t width, height;
    std::uint64_t epoch = ++next_epoch;
    std::mutex mutex;
    std::atomic<bool> failed{false};
    struct DsvCacheEntry {
        Com<ID3D11DepthStencilView> view;
        Com<ID3D11Texture2D> texture;
        std::uint32_t width = 0, height = 0;
        bool accepted = false;
    };
    struct DssCacheEntry {
        Com<ID3D11DepthStencilState> state;
        bool depth_write = false;
        D3D11_COMPARISON_FUNC func = D3D11_COMPARISON_LESS;
    };
    struct Context {
        Com<ID3D11DeviceContext> owner;
        Com<ID3D11DeviceContext1> extended;
        bool extended_checked = false;
        bool is_immediate = false;
        std::vector<Event> events;
        std::array<DsvCacheEntry, 16> dsv_cache{};
        std::size_t dsv_cache_count = 0;
        std::array<DssCacheEntry, 16> dss_cache{};
        std::size_t dss_cache_count = 0;
        // Last snapshotted VS CB bindings & upload generation for exact dedup.
        bool snap_valid = false;
        ID3D11Texture2D* snap_depth = nullptr;
        DepthViewportRect snap_vp{};
        std::uint64_t snap_upload_gen = 0;
        std::array<Com<ID3D11Buffer>, kBindings> snap_cbs{};
        std::array<UINT, kBindings> snap_first{};
        std::array<UINT, kBindings> snap_counts{};
    };
    std::unordered_map<ID3D11DeviceContext*, Context> contexts;
    SceneFrame frame;
    Com<ID3D11Texture2D> first_source;
    std::uint32_t first_width = 0, first_height = 0;
    std::array<const void*, 16> seen_targets{};
    std::size_t seen_count = 0;

    void note_target(const void* target) noexcept {
        for (std::size_t i = 0; i < seen_count; ++i)
            if (seen_targets[i] == target)
                return;
        if (seen_count < seen_targets.size())
            seen_targets[seen_count++] = target;
    }

    Impl(ID3D11Device* value, std::uint32_t w, std::uint32_t h) : width(w), height(h) {
        device.p = value;
        if (value) {
            value->AddRef();
            Com<ID3D11DeviceContext> imm;
            value->GetImmediateContext(&imm.p);
            immediate_ptr = imm.p;
        }
        if (!value || !w || !h || w > 16384 || h > 16384) {
            note_failure("invalid device or size");
            failed = true;
        }
    }
    bool owns(ID3D11DeviceContext* context) const noexcept {
        if (!context || failed)
            return false;
        if (context == immediate_ptr)
            return true;
        Com<ID3D11Device> owner;
        context->GetDevice(&owner.p);
        return owner.p == device.p;
    }
    bool source(ID3D11DepthStencilView* view, Com<ID3D11Texture2D>& result,
                std::uint32_t* out_width = nullptr, std::uint32_t* out_height = nullptr) noexcept {
        if (!view)
            return false;
        Com<ID3D11Resource> resource;
        view->GetResource(&resource.p);
        if (!resource.p || FAILED(resource.p->QueryInterface(__uuidof(ID3D11Texture2D),
                                                             reinterpret_cast<void**>(&result.p))))
            return false;
        D3D11_TEXTURE2D_DESC desc{};
        result.p->GetDesc(&desc);
        D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
        view->GetDesc(&dsv);
        char name[160]{};
        UINT size = sizeof(name) - 1;
        if (FAILED(result.p->GetPrivateData(WKPDID_D3DDebugObjectName, &size, name)) ||
            size >= sizeof(name))
            return reject_name(nullptr);
        if (!scene_family_name(name))
            return reject_name(name);
        if (desc.SampleDesc.Count != 1) {
            char reason[64]{};
            std::snprintf(reason, sizeof(reason), "target multisample %u",
                          static_cast<unsigned>(desc.SampleDesc.Count));
            note_family(name, desc.Width, desc.Height);
            note_failure(reason);
            return reject_name(name);
        }
        if (desc.ArraySize != 1 || desc.MipLevels != 1 ||
            dsv.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D || dsv.Texture2D.MipSlice != 0 ||
            (dsv.Flags & D3D11_DSV_READ_ONLY_DEPTH) != 0 ||
            (dsv.Format != DXGI_FORMAT_D24_UNORM_S8_UINT &&
             dsv.Format != DXGI_FORMAT_D32_FLOAT)) {
            note_family(name, desc.Width, desc.Height);
            note_failure("target depth view or format");
            return reject_name(name);
        }
        if (!scene_name_matches(name, desc.Width, desc.Height)) {
            note_family(name, desc.Width, desc.Height);
            note_failure("target name");
            return reject_name(name);
        }
        if (out_width)
            *out_width = desc.Width;
        if (out_height)
            *out_height = desc.Height;
        gMatchedDraws.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    Context* record(ID3D11DeviceContext* context) {
        auto found = contexts.find(context);
        if (found != contexts.end())
            return &found->second;
        if (contexts.size() >= kMaxContexts) {
            note_failure("context budget");
            failed = true;
            return nullptr;
        }
        auto& entry = contexts.try_emplace(context).first->second;
        entry.owner.p = context;
        context->AddRef();
        entry.is_immediate = (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE);
        return &entry;
    }
    bool lookup_source_cached(Context& ctx_rec, ID3D11DepthStencilView* view,
                              ID3D11Texture2D*& out_tex, std::uint32_t& out_width,
                              std::uint32_t& out_height) noexcept {
        if (!view)
            return false;
        for (std::size_t i = 0; i < ctx_rec.dsv_cache_count; ++i) {
            auto& e = ctx_rec.dsv_cache[i];
            if (e.view.p == view) {
                if (!e.accepted)
                    return false;
                out_tex = e.texture.p;
                out_width = e.width;
                out_height = e.height;
                gMatchedDraws.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
        }
        Com<ID3D11Texture2D> tex;
        std::uint32_t tw = 0, th = 0;
        const bool ok = source(view, tex, &tw, &th);
        std::size_t slot = ctx_rec.dsv_cache_count;
        if (slot < ctx_rec.dsv_cache.size()) {
            ++ctx_rec.dsv_cache_count;
        } else {
            slot = ctx_rec.dsv_cache.size() - 1;
        }
        auto& dst = ctx_rec.dsv_cache[slot];
        dst.view.reset(view);
        view->AddRef();
        dst.texture.reset(tex.p);
        if (tex.p)
            tex.p->AddRef();
        dst.width = tw;
        dst.height = th;
        dst.accepted = ok;
        if (!ok) {
            if (ctx_rec.is_immediate)
                imm_rejected_dsv.store(view, std::memory_order_release);
            return false;
        }
        out_tex = dst.texture.p;
        out_width = tw;
        out_height = th;
        return true;
    }
    void lookup_dss_cached(Context& ctx_rec, ID3D11DepthStencilState* state, bool& depth_write,
                           D3D11_COMPARISON_FUNC& func) noexcept {
        if (!state) {
            depth_write = true;
            func = D3D11_COMPARISON_LESS;
            return;
        }
        for (std::size_t i = 0; i < ctx_rec.dss_cache_count; ++i) {
            const auto& e = ctx_rec.dss_cache[i];
            if (e.state.p == state) {
                depth_write = e.depth_write;
                func = e.func;
                return;
            }
        }
        D3D11_DEPTH_STENCIL_DESC desc{};
        state->GetDesc(&desc);
        depth_write = desc.DepthEnable && desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
        func = desc.DepthFunc;
        std::size_t slot = ctx_rec.dss_cache_count;
        if (slot < ctx_rec.dss_cache.size()) {
            ++ctx_rec.dss_cache_count;
        } else {
            slot = ctx_rec.dss_cache.size() - 1;
        }
        auto& dst = ctx_rec.dss_cache[slot];
        dst.state.reset(state);
        state->AddRef();
        dst.depth_write = depth_write;
        dst.func = func;
    }
    void apply(const Event& event) {
        gLastEvent.store(static_cast<std::uint32_t>(event.incompatible_view
                                                        ? EventKind::incompatible
                                                    : event.uncalibrated
                                                        ? EventKind::uncalibrated
                                                    : event.clear ? EventKind::clear
                                                                  : EventKind::ready),
                         std::memory_order_relaxed);
        if (frame.result == SceneResult::ambiguous)
            return;
        if (event.depth_upscale_blit) {
            if (frame.result == SceneResult::ready && frame.resources &&
                frame.resources->depth.p == event.source->depth.p &&
                frame.viewport.is_subrect() &&
                event.source->viewport == DepthViewportRect::full(frame.width, frame.height)) {
                frame.calibration_viewport = frame.viewport;
                frame.viewport = event.source->viewport;
                return;
            }
            if (frame.resources && frame.resources->depth.p == event.source->depth.p) {
                note_failure("depth function=ALWAYS");
                gLastEvent.store(static_cast<std::uint32_t>(EventKind::incompatible),
                                 std::memory_order_relaxed);
                frame.resources.reset();
                frame.result = SceneResult::incompatible_view;
                frame.width = frame.height = 0;
                frame.viewport = {};
                frame.calibration_viewport = {};
            }
            return;
        }
        if (event.incompatible_view) {
            if (frame.resources && frame.resources->depth.p == event.source->depth.p) {
                frame.resources.reset();
                frame.result = SceneResult::incompatible_view;
                frame.width = frame.height = 0;
                frame.viewport = {};
                frame.calibration_viewport = {};
            }
            return;
        }
        if (event.uncalibrated) {
            const bool chosen = frame.resources && frame.resources->depth.p == event.source->depth.p;
            if (!chosen && frame.width && event.source->width < frame.width)
                return;
            if (!chosen) {
                frame.resources.reset();
                frame.result = SceneResult::missing;
                frame.width = frame.height = 0;
                frame.viewport = {};
                frame.calibration_viewport = {};
            }
            return;
        }
        if (event.clear) {
            if ((frame.resources && frame.resources->depth.p == event.source->depth.p) ||
                (frame.result == SceneResult::incompatible_view &&
                 first_source.p == event.source->depth.p)) {
                frame.resources.reset();
                frame.result = SceneResult::cleared;
                frame.width = frame.height = 0;
                frame.viewport = {};
                frame.calibration_viewport = {};
            }
            return;
        }
        // Once the chosen target has entered incompatible_view this frame, keep
        // it failed-closed until an explicit depth clear or frame consume so
        // multi-draw incompatible passes behave identically on immediate and
        // deferred contexts.
        if (frame.result == SceneResult::incompatible_view &&
            first_source.p == event.source->depth.p)
            return;
        if (frame.result == SceneResult::ready && frame.resources &&
            frame.resources->depth.p == event.source->depth.p && frame.viewport.valid() &&
            (event.source->viewport != frame.viewport ||
             event.source->viewport != frame.calibration_viewport)) {
            note_failure("viewport overwrite");
            frame.resources.reset();
            frame.result = SceneResult::incompatible_view;
            frame.width = frame.height = 0;
            frame.viewport = {};
            frame.calibration_viewport = {};
            return;
        }
        if (first_source.p) {
            const bool same = first_source.p == event.source->depth.p;
            const auto chosen_area = std::uint64_t(first_width) * first_height;
            const auto incoming_area = std::uint64_t(event.source->width) * event.source->height;
            if (!same && incoming_area < chosen_area)
                return;
            if (!same && incoming_area == chosen_area) {
                frame = {SceneResult::ambiguous, {}, 0, 0, {}, {}};
                return;
            }
            if (!same) {
                first_source.p->Release();
                first_source.p = event.source->depth.p;
                first_source.p->AddRef();
                first_width = event.source->width;
                first_height = event.source->height;
            }
        } else {
            first_source.p = event.source->depth.p;
            first_source.p->AddRef();
            first_width = event.source->width;
            first_height = event.source->height;
        }
        std::shared_ptr<SceneResources> chosen_resources = event.source;
        if (frame.result == SceneResult::ready && frame.resources &&
            frame.resources->depth.p == event.source->depth.p &&
            frame.resources.get() != event.source.get()) {
            // Merge earlier PerView CBs across deferred command lists or
            // deferred->immediate transitions without mutating cached CL state.
            auto merged = clone_scene_resources(*event.source);
            merge_preserved_calibration(*merged, *frame.resources);
            chosen_resources = std::move(merged);
        }
        frame = {SceneResult::ready, std::move(chosen_resources), event.source->width,
                 event.source->height, event.source->viewport, event.source->viewport};
    }
    bool snapshot(ID3D11DeviceContext* context, Context& ctx_rec, SceneResources& target,
                  bool allow_dedup) {
        std::array<ID3D11Buffer*, kBindings> bindings{};
        std::array<UINT, kBindings> first{}, counts{};
        if (!ctx_rec.extended_checked) {
            ctx_rec.extended_checked = true;
            context->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                    reinterpret_cast<void**>(&ctx_rec.extended.p));
        }
        if (ctx_rec.extended.p) {
            ctx_rec.extended.p->VSGetConstantBuffers1(0, kBindings, bindings.data(), first.data(),
                                                      counts.data());
        } else {
            context->VSGetConstantBuffers(0, kBindings, bindings.data());
        }

        const std::uint64_t upload_gen = gBufferUploadGen.load(std::memory_order_acquire);
        if (allow_dedup && ctx_rec.snap_valid && ctx_rec.snap_depth == target.depth.p &&
            ctx_rec.snap_vp == target.viewport && ctx_rec.snap_upload_gen == upload_gen &&
            target.count > 0) {
            bool identical = true;
            for (std::size_t slot = 0; slot < kBindings; ++slot) {
                if (ctx_rec.snap_cbs[slot].p != bindings[slot] ||
                    ctx_rec.snap_first[slot] != first[slot] ||
                    ctx_rec.snap_counts[slot] != counts[slot]) {
                    identical = false;
                    break;
                }
            }
            if (identical) {
                for (auto* b : bindings) {
                    if (b)
                        b->Release();
                }
                return true;
            }
        }

        // Merge current draw's >=464B VS CBs into the front of target.buffers[]
        // while preserving distinct earlier (buffer, offset) entries behind them
        // up to kBindings. A late non-PerView draw (veil/decal/bone constants)
        // therefore never wipes an earlier valid PerView CB, while re-uploading
        // the same (buffer, offset) replaces its previous copy in place.
        struct Incoming {
            ID3D11Buffer* raw = nullptr;
            std::uint32_t offset = 0;
            std::uint32_t bytes = 0;
        };
        std::array<Incoming, kBindings> incoming{};
        std::size_t incoming_count = 0;
        for (std::size_t slot = 0; slot < kBindings; ++slot) {
            ID3D11Buffer* raw = bindings[slot];
            if (!raw)
                continue;
            D3D11_BUFFER_DESC desc{};
            raw->GetDesc(&desc);
            const auto offset = std::uint64_t(first[slot]) * 16;
            if (offset > desc.ByteWidth)
                continue;
            auto bytes = std::min<std::uint64_t>(640, desc.ByteWidth - offset);
            if (ctx_rec.extended.p)
                bytes = std::min<std::uint64_t>(bytes, std::uint64_t(counts[slot]) * 16);
            if (bytes < 464)
                continue;
            bool dup = false;
            for (std::size_t j = 0; j < incoming_count; ++j) {
                if (incoming[j].raw == raw && incoming[j].offset == offset) {
                    if (bytes > incoming[j].bytes)
                        incoming[j].bytes = static_cast<std::uint32_t>(bytes);
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                incoming[incoming_count++] = {raw, static_cast<std::uint32_t>(offset),
                                              static_cast<std::uint32_t>(bytes)};
            }
        }
        if (!incoming_count) {
            for (auto* b : bindings) {
                if (b)
                    b->Release();
            }
            ctx_rec.snap_valid = false;
            return false;
        }

        const std::size_t old_count = target.count;
        std::array<ID3D11Buffer*, kBindings> old_bufs{};
        std::array<ID3D11Buffer*, kBindings> old_srcs{};
        for (std::size_t i = 0; i < kBindings; ++i) {
            old_bufs[i] = target.buffers[i].p;
            target.buffers[i].p = nullptr;
            old_srcs[i] = target.source_buffers[i].p;
            target.source_buffers[i].p = nullptr;
        }
        const auto old_sizes = target.sizes;
        const auto old_keys = target.source_keys;
        const auto old_offs = target.source_offsets;
        const auto old_gens = target.source_gens;
        std::array<bool, kBindings> old_taken{};

        auto acquire_staging = [&](ID3D11Buffer*& out_buf) -> bool {
            // Prefer an already-allocated spare staging slot (pool tail first).
            for (std::size_t k = kBindings; k-- > old_count;) {
                if (!old_taken[k] && old_bufs[k]) {
                    old_taken[k] = true;
                    out_buf = old_bufs[k];
                    old_bufs[k] = nullptr;
                    return true;
                }
            }
            // Only evict the oldest active entry when keeping all untaken
            // earlier entries alongside incoming bindings would exceed kBindings.
            std::size_t untaken_old = 0;
            for (std::size_t k = 0; k < old_count; ++k) {
                if (!old_taken[k] && old_bufs[k])
                    ++untaken_old;
            }
            if (incoming_count + untaken_old > kBindings) {
                for (std::size_t k = old_count; k-- > 0;) {
                    if (!old_taken[k] && old_bufs[k]) {
                        old_taken[k] = true;
                        out_buf = old_bufs[k];
                        old_bufs[k] = nullptr;
                        return true;
                    }
                }
            }
            D3D11_BUFFER_DESC copy{};
            copy.ByteWidth = 640u;
            copy.Usage = D3D11_USAGE_DEFAULT;
            if (FAILED(device.p->CreateBuffer(&copy, nullptr, &out_buf))) {
                note_failure("calibration buffer");
                out_buf = nullptr;
                return false;
            }
            return true;
        };

        // Mark matching (raw, offset) entries first so acquire_staging never
        // steals a staging buffer that an incoming binding is about to reuse.
        std::array<int, kBindings> match_idx{};
        match_idx.fill(-1);
        for (std::size_t i = 0; i < incoming_count; ++i) {
            for (std::size_t k = 0; k < old_count; ++k) {
                if (!old_taken[k] && old_srcs[k] == incoming[i].raw &&
                    old_offs[k] == incoming[i].offset) {
                    old_taken[k] = true;
                    match_idx[i] = static_cast<int>(k);
                    break;
                }
            }
        }

        std::size_t next_count = 0;
        for (std::size_t i = 0; i < incoming_count; ++i) {
            const auto& in = incoming[i];
            ID3D11Buffer* dst_buf = nullptr;
            bool need_copy = true;
            if (match_idx[i] >= 0) {
                const std::size_t k = static_cast<std::size_t>(match_idx[i]);
                dst_buf = old_bufs[k];
                old_bufs[k] = nullptr;
                if (dst_buf && old_gens[k] == upload_gen && old_sizes[k] == in.bytes)
                    need_copy = false;
            }
            if (!dst_buf && !acquire_staging(dst_buf))
                continue;
            if (need_copy) {
                const D3D11_BOX range{in.offset, 0, 0, in.offset + in.bytes, 1, 1};
                context->CopySubresourceRegion(dst_buf, 0, 0, 0, 0, in.raw, 0, &range);
            }
            target.buffers[next_count].p = dst_buf;
            target.sizes[next_count] = in.bytes;
            target.source_buffers[next_count].reset(in.raw);
            in.raw->AddRef();
            target.source_keys[next_count] = reinterpret_cast<std::uintptr_t>(in.raw);
            target.source_offsets[next_count] = in.offset;
            target.source_gens[next_count] = upload_gen;
            ++next_count;
        }
        if (!next_count) {
            // Restore previous calibration untouched if all buffer allocations failed.
            for (std::size_t k = 0; k < kBindings; ++k) {
                target.buffers[k].p = old_bufs[k];
                old_bufs[k] = nullptr;
                target.source_buffers[k].p = old_srcs[k];
                old_srcs[k] = nullptr;
            }
            target.sizes = old_sizes;
            target.source_keys = old_keys;
            target.source_offsets = old_offs;
            target.source_gens = old_gens;
            target.count = old_count;
            for (auto* b : bindings) {
                if (b)
                    b->Release();
            }
            ctx_rec.snap_valid = false;
            return false;
        }
        // Preserve distinct earlier CB snapshots behind the newest draw's CBs.
        for (std::size_t k = 0; k < old_count && next_count < kBindings; ++k) {
            if (!old_taken[k] && old_bufs[k]) {
                old_taken[k] = true;
                target.buffers[next_count].p = old_bufs[k];
                old_bufs[k] = nullptr;
                target.sizes[next_count] = old_sizes[k];
                target.source_buffers[next_count].p = old_srcs[k];
                old_srcs[k] = nullptr;
                target.source_keys[next_count] = old_keys[k];
                target.source_offsets[next_count] = old_offs[k];
                target.source_gens[next_count] = old_gens[k];
                ++next_count;
            }
        }
        // Release any unpreserved old source CB refs and keep spare 640B
        // staging buffers in the tail pool.
        std::size_t pool_slot = next_count;
        for (std::size_t k = 0; k < kBindings; ++k) {
            if (old_srcs[k]) {
                old_srcs[k]->Release();
                old_srcs[k] = nullptr;
            }
            if (!old_bufs[k])
                continue;
            if (pool_slot < kBindings) {
                target.buffers[pool_slot].p = old_bufs[k];
                target.sizes[pool_slot] = 0;
                target.source_buffers[pool_slot].reset();
                target.source_keys[pool_slot] = 0;
                target.source_offsets[pool_slot] = 0;
                target.source_gens[pool_slot] = 0;
                ++pool_slot;
            } else {
                old_bufs[k]->Release();
            }
            old_bufs[k] = nullptr;
        }
        target.count = next_count;
        ctx_rec.snap_valid = true;
        ctx_rec.snap_depth = target.depth.p;
        ctx_rec.snap_vp = target.viewport;
        ctx_rec.snap_upload_gen = upload_gen;
        for (std::size_t slot = 0; slot < kBindings; ++slot) {
            // Transfer ownership of bindings[slot] ref from VSGetConstantBuffers into snap_cbs.
            ctx_rec.snap_cbs[slot].reset(bindings[slot]);
            ctx_rec.snap_first[slot] = first[slot];
            ctx_rec.snap_counts[slot] = counts[slot];
        }
        return true;
    }
};

SceneTracker::SceneTracker(ID3D11Device* device, std::uint32_t width, std::uint32_t height)
    : impl(std::make_unique<Impl>(device, width, height)) {
    gRecordingWidth.store(width, std::memory_order_relaxed);
    gRecordingHeight.store(height, std::memory_order_relaxed);
}
SceneTracker::~SceneTracker() = default;

void SceneTracker::draw(ID3D11DeviceContext* context) noexcept {
    if (!impl->owns(context))
        return;
    gDrawCalls.fetch_add(1, std::memory_order_relaxed);
    try {
        Com<ID3D11DepthStencilView> dsv;
        context->OMGetRenderTargets(0, nullptr, &dsv.p);
        if (!dsv.p)
            return;
        if (context == impl->immediate_ptr &&
            dsv.p == impl->imm_rejected_dsv.load(std::memory_order_acquire))
            return;
        std::lock_guard<std::mutex> lock(impl->mutex);
        auto* record = impl->record(context);
        if (!record)
            return;
        ID3D11Texture2D* texture = nullptr;
        std::uint32_t texture_width = 0, texture_height = 0;
        if (!impl->lookup_source_cached(*record, dsv.p, texture, texture_width, texture_height))
            return;
        Com<ID3D11DepthStencilState> state;
        UINT stencil = 0;
        context->OMGetDepthStencilState(&state.p, &stencil);
        bool depth_write = false;
        D3D11_COMPARISON_FUNC depth_func = D3D11_COMPARISON_LESS;
        impl->lookup_dss_cached(*record, state.p, depth_write, depth_func);
        if (!depth_write)
            return;
        UINT count = 1;
        D3D11_VIEWPORT viewport{};
        context->RSGetViewports(&count, &viewport);
        const auto aligned_int = [](float v) noexcept {
            return std::isfinite(v) && v >= 0.0f && std::abs(v - std::round(v)) <= 0.001f;
        };
        DepthViewportRect vp_rect{};
        bool valid_viewport = false;
        if (count == 1 && viewport.MinDepth == 0.0f && viewport.MaxDepth == 1.0f &&
            aligned_int(viewport.TopLeftX) && aligned_int(viewport.TopLeftY) &&
            aligned_int(viewport.Width) && aligned_int(viewport.Height)) {
            vp_rect.tex_w = texture_width;
            vp_rect.tex_h = texture_height;
            vp_rect.vp_x = static_cast<std::uint32_t>(std::lround(viewport.TopLeftX));
            vp_rect.vp_y = static_cast<std::uint32_t>(std::lround(viewport.TopLeftY));
            vp_rect.vp_w = static_cast<std::uint32_t>(std::lround(viewport.Width));
            vp_rect.vp_h = static_cast<std::uint32_t>(std::lround(viewport.Height));
            const bool full_viewport = vp_rect.vp_x == 0 && vp_rect.vp_y == 0 &&
                                       vp_rect.vp_w == texture_width &&
                                       vp_rect.vp_h == texture_height;
            const bool scaled_subrect = vp_rect.valid() && vp_rect.vp_w >= 64 && vp_rect.vp_h >= 64;
            valid_viewport = vp_rect.valid() && (full_viewport || scaled_subrect);
        }
        const bool reversed_test = depth_func == D3D11_COMPARISON_GREATER_EQUAL ||
                                   depth_func == D3D11_COMPARISON_GREATER;
        const bool value_preserving = depth_func == D3D11_COMPARISON_EQUAL;
        const bool supported = valid_viewport && reversed_test;
        const bool harmless = valid_viewport && value_preserving;
        // Under <100% render scale (mat_viewportscale < 1, FSR1/2, DLSS, or
        // dynamic resolution), Source 2 renders the world depth pass into a
        // sub-rect viewport and then executes a depth-only (no RTV) fullscreen
        // ALWAYS pixel-shader blit sampling the sub-rect depth SRV to upscale
        // depth to the full texture. Recognize that exact blit so apply() can
        // promote the texture viewport to full-res while keeping the world
        // pass's verified PerView calibration viewport.
        bool depth_upscale_blit = false;
        if (!supported && !harmless && valid_viewport &&
            depth_func == D3D11_COMPARISON_ALWAYS && !vp_rect.is_subrect()) {
            ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
            context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, nullptr);
            bool any_rtv = false;
            for (auto* rt : rtvs) {
                if (rt) {
                    any_rtv = true;
                    rt->Release();
                }
            }
            if (!any_rtv) {
                Com<ID3D11PixelShader> ps;
                context->PSGetShader(&ps.p, nullptr, nullptr);
                if (ps.p) {
                    Com<ID3D11ShaderResourceView> srv0;
                    context->PSGetShaderResources(0, 1, &srv0.p);
                    if (srv0.p)
                        depth_upscale_blit = true;
                }
            }
        }
        impl->note_target(texture);
        if (!supported && !harmless && !depth_upscale_blit &&
            (!impl->first_source.p || impl->first_source.p == texture)) {
            if (valid_viewport) {
                char reason[64]{};
                std::snprintf(reason, sizeof(reason), "depth function=%s",
                              comparison_name(depth_func));
                note_failure(reason);
            } else {
                note_failure("viewport");
            }
        }
        if (harmless)
            return;
        const bool reused = supported && !record->events.empty() &&
                            !record->events.back().clear &&
                            !record->events.back().incompatible_view &&
                            !record->events.back().uncalibrated &&
                            !record->events.back().depth_upscale_blit &&
                            record->events.back().source->depth.p == texture &&
                            record->events.back().source->viewport == vp_rect;
        std::shared_ptr<SceneResources> snapshot;
        if (reused) {
            snapshot = record->events.back().source;
            snapshot->width = texture_width;
            snapshot->height = texture_height;
            snapshot->viewport = vp_rect;
        } else {
            snapshot = std::make_shared<SceneResources>();
            snapshot->depth.p = texture;
            texture->AddRef();
            snapshot->width = texture_width;
            snapshot->height = texture_height;
            snapshot->viewport = vp_rect;
        }
        const bool allow_dedup = reused;
        const bool usable = supported && impl->snapshot(context, *record, *snapshot, allow_dedup);
        const bool uncalibrated = supported && !usable;
        if (!reused) {
            if (uncalibrated)
                note_failure("calibration snapshot");
            append_event(record->events,
                         {false, snapshot, !supported && !depth_upscale_blit, uncalibrated,
                          depth_upscale_blit});
        } else if (uncalibrated) {
            // Reused event already holds an earlier verified calibration on
            // this exact target/viewport; keep it calibrated for deferred
            // replay without recording a spurious failure reason.
            gLastEvent.store(static_cast<std::uint32_t>(EventKind::uncalibrated),
                             std::memory_order_relaxed);
            return;
        }
        if (record->is_immediate)
            impl->apply(record->events.back());
    } catch (...) {
        note_failure("draw exception");
        impl->failed = true;
    }
}
void SceneTracker::clear(ID3D11DeviceContext* context, ID3D11DepthStencilView* depth,
                         unsigned flags) noexcept {
    if (!impl->owns(context) || !(flags & D3D11_CLEAR_DEPTH))
        return;
    try {
        Com<ID3D11Texture2D> source;
        std::uint32_t source_width = 0, source_height = 0;
        if (!impl->source(depth, source, &source_width, &source_height))
            return;
        std::lock_guard<std::mutex> lock(impl->mutex);
        impl->note_target(source.p);
        auto* record = impl->record(context);
        if (!record)
            return;
        auto snapshot = std::make_shared<SceneResources>();
        snapshot->depth.p = source.p;
        source.p->AddRef();
        snapshot->width = source_width;
        snapshot->height = source_height;
        append_event(record->events, {true, snapshot, false, false});
        if (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
            impl->apply(record->events.back());
    } catch (...) {
        note_failure("clear exception");
        impl->failed = true;
    }
}
void SceneTracker::finish(ID3D11DeviceContext* context, ID3D11CommandList* list) noexcept {
    if (!impl->owns(context) || !list)
        return;
    try {
        std::lock_guard<std::mutex> lock(impl->mutex);
        CommandData data;
        data.epoch = impl->epoch;
        auto found = impl->contexts.find(context);
        if (found != impl->contexts.end()) {
            data.events = std::move(found->second.events);
            for (auto& ev : data.events) {
                if (ev.source)
                    ev.source->release_source_refs();
            }
            impl->contexts.erase(found);
        }
        auto* holder = new CommandHolder(std::move(data));
        const auto result = list->SetPrivateDataInterface(kCommandData, holder);
        holder->Release();
        if (FAILED(result)) {
            note_failure("command list tagging");
            impl->failed = true;
        }
    } catch (...) {
        note_failure("finish exception");
        impl->failed = true;
    }
}
void SceneTracker::execute(ID3D11DeviceContext* context, ID3D11CommandList* list) noexcept {
    if (!impl->owns(context) || !list)
        return;
    try {
        Com<IUnknown> holder;
        UINT size = sizeof(holder.p);
        Com<CommandInterface> commands;
        const bool known = SUCCEEDED(list->GetPrivateData(kCommandData, &size, &holder.p)) &&
                           size == sizeof(holder.p) && holder.p &&
                           SUCCEEDED(holder.p->QueryInterface(
                               kCommandType, reinterpret_cast<void**>(&commands.p))) &&
                           commands.p->data().epoch == impl->epoch;
        std::lock_guard<std::mutex> lock(impl->mutex);
        if (!known) {
            impl->frame = {SceneResult::untracked_commands, {}};
            return;
        }
        for (const auto& event : commands.p->data().events)
            impl->apply(event);
    } catch (...) {
        note_failure("execute exception");
        impl->failed = true;
    }
}
SceneFrame SceneTracker::consume(ID3D11DeviceContext* immediate) noexcept {
    if (!impl->owns(immediate) || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        gLastResult.store(static_cast<std::uint32_t>(SceneResult::failed),
                          std::memory_order_relaxed);
        return {SceneResult::failed, {}};
    }
    try {
        std::lock_guard<std::mutex> lock(impl->mutex);
        SceneFrame result = std::move(impl->frame);
        if (result.resources)
            result.resources->release_source_refs();
        impl->frame = {};
        impl->first_source.reset();
        impl->first_width = impl->first_height = 0;
        impl->imm_rejected_dsv.store(nullptr, std::memory_order_release);
        impl->contexts.erase(immediate);
        gConsumedEvent.store(gLastEvent.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
        gConsumedTargets.store(static_cast<std::uint32_t>(impl->seen_count),
                               std::memory_order_relaxed);
        impl->seen_count = 0;
        {
            std::unique_lock<std::mutex> failure(gFailureMutex, std::try_to_lock);
            if (failure.owns_lock()) {
                std::snprintf(gConsumedFailure, sizeof(gConsumedFailure), "%s", gLastFailure);
                gLastFailure[0] = '\0';
            }
        }
        {
            std::unique_lock<std::mutex> rejected(gDiagnosticMutex, std::try_to_lock);
            if (rejected.owns_lock()) {
                std::snprintf(gConsumedRejected, sizeof(gConsumedRejected), "%s", gLastRejected);
                gLastRejected[0] = '\0';
            }
        }
        if (impl->failed) {
            gLastResult.store(static_cast<std::uint32_t>(SceneResult::failed),
                              std::memory_order_relaxed);
            return {SceneResult::failed, {}};
        }
        if (result.result == SceneResult::ready && result.width && result.height) {
            gSceneWidth.store(result.width, std::memory_order_relaxed);
            gSceneHeight.store(result.height, std::memory_order_relaxed);
        }
        gLastResult.store(static_cast<std::uint32_t>(result.result), std::memory_order_relaxed);
        return result;
    } catch (...) {
        note_failure("consume exception");
        impl->failed = true;
        gLastResult.store(static_cast<std::uint32_t>(SceneResult::failed),
                          std::memory_order_relaxed);
        return {SceneResult::failed, {}};
    }
}
const char* scene_diagnostic() noexcept {
    static thread_local char text[512]{};
    char rejected[128]{};
    char family[160]{};
    unsigned family_width = 0, family_height = 0;
    unsigned long long family_draws = 0;
    {
        std::unique_lock<std::mutex> lock(gDiagnosticMutex, std::try_to_lock);
        if (lock.owns_lock()) {
            std::snprintf(rejected, sizeof(rejected), "%s", gConsumedRejected);
            std::snprintf(family, sizeof(family), "%s", gFamilySeen);
            family_width = static_cast<unsigned>(gFamilyWidth);
            family_height = static_cast<unsigned>(gFamilyHeight);
            family_draws = static_cast<unsigned long long>(gFamilyDraws);
        }
    }
    char failure[128]{};
    {
        std::unique_lock<std::mutex> lock(gFailureMutex, std::try_to_lock);
        if (lock.owns_lock())
            std::snprintf(failure, sizeof(failure), "%s", gConsumedFailure);
    }
    char recording[32]{};
    std::snprintf(recording, sizeof(recording), "%ux%u",
                  static_cast<unsigned>(gRecordingWidth.load(std::memory_order_relaxed)),
                  static_cast<unsigned>(gRecordingHeight.load(std::memory_order_relaxed)));
    char scene[32]{};
    std::snprintf(scene, sizeof(scene), "%ux%u",
                  static_cast<unsigned>(gSceneWidth.load(std::memory_order_relaxed)),
                  static_cast<unsigned>(gSceneHeight.load(std::memory_order_relaxed)));
    char observed[224]{};
    if (family[0])
        std::snprintf(observed, sizeof(observed), "%ux%u x%llu", family_width, family_height,
                      family_draws);
    else if (rejected[0])
        std::snprintf(observed, sizeof(observed), "%s", rejected);
    std::snprintf(text, sizeof(text),
                  "scene result=%s why=%s recording=%s scene=%s observed=%s event=%s targets=%u "
                  "draws=%llu matched=%llu hooks=%u",
                  scene_result_name(static_cast<SceneResult>(
                      gLastResult.load(std::memory_order_relaxed))),
                  failure[0] ? failure : "none", recording,
                  gSceneWidth.load(std::memory_order_relaxed) ? scene : "none",
                  observed[0] ? observed : "none",
                  event_kind_name(gConsumedEvent.load(std::memory_order_relaxed)),
                  static_cast<unsigned>(gConsumedTargets.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(gDrawCalls.load(std::memory_order_relaxed)),
                  static_cast<unsigned long long>(gMatchedDraws.load(std::memory_order_relaxed)),
                  gHooksInstalled.load(std::memory_order_relaxed) ? 1u : 0u);
    return text;
}
const char* scene_status_reason() noexcept {
    static thread_local char text[256]{};
    char failure[128]{};
    {
        std::unique_lock<std::mutex> lock(gFailureMutex, std::try_to_lock);
        if (lock.owns_lock())
            std::snprintf(failure, sizeof(failure), "%s", gConsumedFailure);
    }
    std::snprintf(text, sizeof(text), "result=%s why=%s event=%s hooks=%u",
                  scene_result_name(static_cast<SceneResult>(
                      gLastResult.load(std::memory_order_relaxed))),
                  failure[0] ? failure : "none",
                  event_kind_name(gConsumedEvent.load(std::memory_order_relaxed)),
                  gHooksInstalled.load(std::memory_order_relaxed) ? 1u : 0u);
    return text;
}
void scene_note_hooks(bool installed) noexcept {
    gHooksInstalled.store(installed, std::memory_order_relaxed);
}
void scene_note_buffer_upload() noexcept {
    gBufferUploadGen.fetch_add(1, std::memory_order_release);
}
bool scene_target_name(const char* name, std::uint32_t width, std::uint32_t height) noexcept {
    return scene_name_matches(name, width, height);
}
}
