#pragma once
#include <cstddef>
#include <cstdint>
#include "dolly_player_scene_generated.hpp"
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;
struct ID3D11CommandList;
struct ID3D11Resource;
struct ID3D11Buffer;
struct ID3D11RenderTargetView;
struct ID3D11DepthStencilView;
struct D3D11_BOX;
namespace dolly::crypto {
struct CapturedFrame;
}
namespace dolly::player_capture {
using Producer = int(__fastcall*)(std::uintptr_t, void*, void*, void*, void*, std::uint32_t,
                                  unsigned char*, std::uint32_t*, std::uint32_t*);
using ProducerSeptember = int(__fastcall*)(std::uintptr_t, void*, void*, void*, void*,
                                           std::uint32_t, unsigned char*, std::uint32_t*,
                                           std::uint32_t*, std::uint32_t*);
// Preserve the tenth caller-owned output added in build 6712. Each ABI has its
// own entry hook; forwarding never reads a nonexistent legacy stack argument.
inline int forward_producer(Producer legacy, ProducerSeptember september, std::uintptr_t a,
                            void* object, void* mesh, void* opaque, void* params,
                            std::uint32_t mode, unsigned char* flag, std::uint32_t* outA,
                            std::uint32_t* outB, std::uint32_t* outC) {
    return september ? september(a, object, mesh, opaque, params, mode, flag, outA, outB, outC)
                     : legacy(a, object, mesh, opaque, params, mode, flag, outA, outB);
}
// A null profile keeps capture unavailable. The bridge selects one complete
// reviewed scene/renderer pair; ABI, producer and layout cannot be mixed.
void configure(std::uintptr_t scene, const SceneProfile* profile) noexcept;
void tick() noexcept;
using PoseObserver = void (*)(std::uint32_t owner, std::uint32_t scene_frame) noexcept;
void set_pose_observer(PoseObserver) noexcept;
std::uint32_t pose_scene_frame() noexcept;
// Optional read-only observer for the owning CSceneWorld* (`[obj + 0xD0]`)
// at the reviewed mesh producer. The scene sandbox runtime installs it; the
// hook forwards the raw pointer without validating or dereferencing it.
using SceneWorldObserver = void (*)(void* world) noexcept;
void set_scene_world_observer(SceneWorldObserver) noexcept;
struct ActiveParticleEffect {
    std::uintptr_t effect = 0;
    std::uintptr_t collection = 0;
};
using ParticleEffectSnapshotFn = std::size_t (*)(ActiveParticleEffect* out, std::size_t max_out,
                                                 std::uintptr_t* particles_base,
                                                 std::uintptr_t* particles_size) noexcept;
void set_particle_effect_snapshot(ParticleEffectSnapshotFn) noexcept;
using EntityHandleResolverFn = std::uintptr_t (*)(std::uint32_t handle) noexcept;
void set_entity_handle_resolver(EntityHandleResolverFn) noexcept;
void present_boundary(ID3D11DeviceContext*) noexcept;
bool layout_hook_requested() noexcept;
bool install_layout_hook(ID3D11Device*) noexcept;
bool prime_creation_metadata() noexcept;
bool draw_hooks_requested() noexcept;
void draw_hooks_result(bool installed) noexcept;
void mapped_upload(ID3D11DeviceContext*, ID3D11Resource*, unsigned sub, unsigned map_type,
                   void* data) noexcept;
void set_hidden_handle(std::uint32_t handle, unsigned site = 0) noexcept;
void set_hidden_handles(std::uint32_t first, std::uint32_t second, unsigned site = 0) noexcept;
std::uint32_t hidden_handle() noexcept;
void set_stage_hidden_handle(std::uint32_t handle) noexcept;
std::uint32_t stage_hidden_handle() noexcept;
bool is_capture_active() noexcept;
bool active_capture_progress(std::uint64_t& frames_written, std::uint64_t& first_qpc,
                             std::uint64_t& qpc_frequency) noexcept;
bool producer_hook_requested() noexcept;
bool install_producer_hook() noexcept;
bool allow_draw(ID3D11DeviceContext*, unsigned instances, unsigned first) noexcept;
void draw(ID3D11DeviceContext*, unsigned method, unsigned vertices, unsigned instances,
          unsigned first) noexcept;
void command(ID3D11DeviceContext*, ID3D11CommandList*, unsigned kind) noexcept;
using IndexedOriginal = void(__stdcall*)(ID3D11DeviceContext*, unsigned, unsigned, unsigned, int,
                                         unsigned);
void redirect_indexed(ID3D11DeviceContext*, unsigned, unsigned, unsigned, int, unsigned,
                      IndexedOriginal) noexcept;
using UpdateOriginal = void(__stdcall*)(ID3D11DeviceContext*, ID3D11Resource*, unsigned,
                                        const D3D11_BOX*, const void*, unsigned, unsigned);
void update(ID3D11DeviceContext*, ID3D11Resource*, unsigned, const D3D11_BOX*, const void*,
            unsigned, unsigned, UpdateOriginal) noexcept;
void publish_replay_time(double seconds, bool completed = false) noexcept;
double current_replay_time() noexcept;

// Stage sandbox CSceneObject* -> {uid, display_name, is_character, is_prop} map
// published by dolly_scene_sandbox_runtime_win.cpp for Cryptomatte classification.
struct StageObjectTag {
    std::uintptr_t scene_object = 0;
    std::uint32_t uid = 0;
    bool is_character = false;
    bool is_prop = false;
    char name[64]{};
};
void publish_stage_object_map(const StageObjectTag* items, std::size_t count) noexcept;

// Draw-level multi-sample Cryptomatte v1.2.0 capture hooks (Hero/Object/Material).
bool crypto_is_armed() noexcept;
bool crypto_in_draw() noexcept;
void crypto_set_armed(bool armed, std::uint32_t layer_mask) noexcept;
void crypto_observe_om(ID3D11DeviceContext* ctx,
                       unsigned num_views,
                       ID3D11RenderTargetView* const* rtvs,
                       ID3D11DepthStencilView* dsv) noexcept;
using DrawIndexedOrig = void(__stdcall*)(ID3D11DeviceContext*, unsigned, unsigned, int);
using DrawOrig = void(__stdcall*)(ID3D11DeviceContext*, unsigned, unsigned);
using DrawInstancedOrig = void(__stdcall*)(ID3D11DeviceContext*, unsigned, unsigned, unsigned, unsigned);
void crypto_after_draw_indexed(ID3D11DeviceContext* c, unsigned n, unsigned start, int base,
                               DrawIndexedOrig orig) noexcept;
void crypto_after_draw(ID3D11DeviceContext* c, unsigned n, unsigned start, DrawOrig orig) noexcept;
void crypto_after_draw_indexed_instanced(ID3D11DeviceContext* c, unsigned n, unsigned instances,
                                         unsigned start, int base, unsigned first,
                                         IndexedOriginal orig) noexcept;
void crypto_after_draw_instanced(ID3D11DeviceContext* c, unsigned n, unsigned instances,
                                 unsigned start, unsigned first, DrawInstancedOrig orig) noexcept;
using CryptoReissueFn = void (*)(void* user) noexcept;
void crypto_after_draw_indirect(ID3D11DeviceContext* c, CryptoReissueFn reissue,
                                void* user) noexcept;
bool crypto_deposit_sample(ID3D11Device* device, ID3D11DeviceContext* immediate,
                           float sample_weight, bool first_sample) noexcept;
bool crypto_resolve_frame(ID3D11Device* device, ID3D11DeviceContext* immediate,
                          std::uint32_t layer_mask, float total_weight,
                          crypto::CapturedFrame& out) noexcept;
void crypto_end_frame() noexcept;
void crypto_reset_resources() noexcept;
void crypto_status(std::uint32_t& unique_ids, bool& overflow) noexcept;

// Live double-draw R8_UINT Hero-ID Matte for Per-Light Hero-Only Isolation Lights (C3-3).
// Shares the OMSetRenderTargets + draw hooks cleanly with Cryptomatte (never stomps it).
bool hero_matte_is_armed() noexcept;
void hero_matte_set_armed(bool armed) noexcept;
ID3D11ShaderResourceView* hero_matte_srv(std::uint32_t& width, std::uint32_t& height) noexcept;
std::uint8_t hero_matte_slot_for_uid(std::uint32_t target_uid) noexcept;
void hero_matte_end_frame() noexcept;
void hero_matte_reset_resources() noexcept;
}
