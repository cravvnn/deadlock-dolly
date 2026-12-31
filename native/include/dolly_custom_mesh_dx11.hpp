#pragma once
// Drop 6 Track A (C6-2 / C6-3):
//   * DLYMSH01 seqlocked SHM wire contract (offset 2,342,912, 32 KiB page).
//   * Clean-room .glb (glTF 2.0 binary) and .obj (Wavefront ASCII) CPU loaders.
//   * Clean-room DirectWrite + earcut bevelled 3D Text mesh generator (with stroke fallback).
//   * DX11 Pre-Weather Depth-Tested Custom Mesh & 3D Text renderer with effective_depth write-out.

#include "dolly_atmosphere.hpp"
#include "dolly_depth_scene.hpp"
#include "dolly_fog_volume.hpp"
#include "dolly_protocol.hpp"
#include "dolly_scene_sandbox.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11Texture2D;
struct D3D11_VIEWPORT;

namespace dolly::custom_mesh_wire {

inline constexpr char kMagic[8] = {'D', 'L', 'Y', 'M', 'S', 'H', '0', '1'};
inline constexpr std::uint32_t kAbi = 1;
inline constexpr std::size_t kOffset = kEditorSceneCustomMeshOffset;
inline constexpr std::size_t kPageBytes = kEditorSceneCustomMeshPageBytes;
inline constexpr std::size_t kMaxSlots = scene_sandbox::kMaxItems;
inline constexpr std::size_t kFontBytes = 48;
inline constexpr std::size_t kSourceBytes = 176;

inline constexpr std::uint32_t kMeshKindFile = 0;
inline constexpr std::uint32_t kMeshKindText3d = 1;

inline constexpr std::uint32_t kShaderLitNpr = 0;
inline constexpr std::uint32_t kShaderLitPbr = 1;
inline constexpr std::uint32_t kShaderUnlit = 2;
inline constexpr std::uint32_t kShaderModeCount = 3;

inline constexpr std::uint32_t kFlagUnlitOverride = 1u << 0;
inline constexpr std::uint32_t kFlagDoubleSided = 1u << 1;
inline constexpr std::uint32_t kFlagCastFogOcclusion = 1u << 2;
inline constexpr std::uint32_t kFlagMask =
    kFlagUnlitOverride | kFlagDoubleSided | kFlagCastFogOcclusion;

#pragma pack(push, 1)
struct Header {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t count;
    std::uint32_t reserved[3];
};

struct MeshWireRow {
    std::uint32_t uid;
    std::uint32_t mesh_kind;
    std::uint32_t shader_mode;
    std::uint32_t flags;
    float tint_rgba[4];
    float emissive_rgb[3];
    float emissive_intensity;
    float roughness;
    float metallic;
    float outline_width;
    float text_size;
    float text_extrude;
    float text_bevel;
    char font_name[kFontBytes];
    char source_text_or_path[kSourceBytes];
    std::uint32_t reserved[6];
};

struct WireBlock {
    Header header;
    MeshWireRow rows[kMaxSlots];
};
#pragma pack(pop)

static_assert(sizeof(Header) == 32, "DLYMSH01 header is 32 bytes");
static_assert(offsetof(Header, sequence) == 8, "DLYMSH01 seqlock offset");
static_assert(sizeof(MeshWireRow) == 320, "DLYMSH01 row is 320 bytes");
static_assert(sizeof(WireBlock) == 20512, "DLYMSH01 block is 20512 bytes");
static_assert(sizeof(WireBlock) <= kPageBytes, "DLYMSH01 fits inside 32 KiB page");
static_assert(kOffset + kPageBytes <= kMappingBytes, "DLYMSH01 fits inside kMappingBytes");

struct Config {
    std::uint32_t sequence = 0;
    std::uint32_t count = 0;
    std::array<MeshWireRow, kMaxSlots> rows{};

    const MeshWireRow* find(std::uint32_t uid) const noexcept {
        for (std::uint32_t i = 0; i < count; ++i)
            if (rows[i].uid == uid)
                return &rows[i];
        return nullptr;
    }
};

bool is_safe_mesh_file_path(std::string_view path) noexcept;
bool decode(const WireBlock& block, Config& out) noexcept;

}  // namespace dolly::custom_mesh_wire

namespace dolly::custom_mesh_dx11 {

inline constexpr std::uint32_t kMaxStageLights = 16;

struct MeshVertex {
    float pos[3]{};
    float normal[3]{0.0f, 0.0f, 1.0f};
    float uv[2]{};
};

struct CpuMesh {
    std::vector<MeshVertex> vertices;
    std::vector<std::uint32_t> indices;
    float base_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    std::vector<std::uint8_t> rgba_tex;
    std::uint32_t tex_w = 0;
    std::uint32_t tex_h = 0;
};

// Pure CPU loaders (thread-safe, engine-free, testable without DX11).
bool load_glb_memory(const std::uint8_t* data, std::size_t size, CpuMesh& out,
                     std::string* error = nullptr) noexcept;
bool load_glb_file(std::string_view path, CpuMesh& out, std::string* error = nullptr) noexcept;
bool load_obj_memory(std::string_view text, CpuMesh& out, std::string* error = nullptr) noexcept;
bool load_obj_file(std::string_view path, CpuMesh& out, std::string* error = nullptr) noexcept;
bool build_text3d_mesh(std::string_view text, std::string_view font_name, float size,
                       float extrude, float bevel, CpuMesh& out) noexcept;

// Live runtime state feeds (called from dolly_editor_win.cpp and scene_sandbox_runtime).
void update_config(const custom_mesh_wire::Config& config) noexcept;
void submit_scene(const scene_sandbox::Config& sandbox_config) noexcept;
void clear_scene() noexcept;
void clear() noexcept;

bool wants_render() noexcept;
std::uint32_t active_count() noexcept;

// Render all visible custom meshes & 3D Text into `target`, depth-tested against
// `frame->texture()`, and return a writable depth texture (`effective_depth`) containing
// scene depth + custom mesh depth for downstream weather, post-FX, ReShade, and Depth EXR.
// Returns nullptr if nothing rendered (caller keeps original scene_sample).
ID3D11Texture2D* render(ID3D11Device* device, ID3D11DeviceContext* ctx,
                        ID3D11RenderTargetView* target, const depth::SceneFrame* frame,
                        bool players_plate_only = false,
                        const atmosphere::Settings* atmo = nullptr) noexcept;

struct ExplicitInstance {
    scene_sandbox::Item item{};
    custom_mesh_wire::MeshWireRow mesh{};
    const CpuMesh* override_cpu_mesh = nullptr;
};

// Direct test/offline entry point accepting explicit depth texture, camera ViewProj,
// reverse-Z flag, instances, stage lights, and atmosphere settings (for WARP DX11 CTest).
ID3D11Texture2D* render_explicit(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                 ID3D11RenderTargetView* target,
                                 ID3D11Texture2D* scene_depth_tex,
                                 std::uint32_t width, std::uint32_t height,
                                 const float view_proj[16], const float cam_pos[3],
                                 bool reverse_z,
                                 const ExplicitInstance* instances, std::uint32_t instance_count,
                                 const fog::StageLightScatter* lights = nullptr,
                                 std::uint32_t light_count = 0,
                                 const atmosphere::Settings* atmo = nullptr,
                                 const D3D11_VIEWPORT* explicit_vp = nullptr) noexcept;

void shutdown_workers() noexcept;
void release_gpu() noexcept;
void shutdown() noexcept;

}  // namespace dolly::custom_mesh_dx11
