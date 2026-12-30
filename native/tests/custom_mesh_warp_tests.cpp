// DX11 WARP CTest for Drop 6 Track A (C6-2 / C6-3):
//   1. DLYMSH01 wire layout (320 B row, 20512 B block) & decode + spawnable() == false.
//   2. Clean-room binary .glb loader (JSON + BIN chunk, Y-up -> Source Z-up).
//   3. Clean-room ASCII .obj loader (quad fan triangulation + auto normals).
//   4. Procedural 3D Text generation (DirectWrite or fallback extrusion).
//   5. WARP DX11 depth occlusion behind near wall + effective_depth write-out.
//   6. WARP DX11 Lit vs Unlit pixel difference & 3D Text rendering.

#include "dolly_custom_mesh_dx11.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool cond, const char* msg) {
    if (!cond)
        throw std::runtime_error(msg);
}

template <class T>
void release(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

std::vector<std::uint8_t> build_custom_glb(const std::string& json_in,
                                           std::vector<std::uint8_t> bin) {
    while (bin.size() % 4 != 0)
        bin.push_back(0);
    std::string json = json_in;
    while (json.size() % 4 != 0)
        json.push_back(' ');

    const std::uint32_t total_len =
        static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + bin.size());
    std::vector<std::uint8_t> glb(total_len, 0);
    std::memcpy(glb.data(), "glTF", 4);
    const std::uint32_t ver = 2;
    std::memcpy(glb.data() + 4, &ver, 4);
    std::memcpy(glb.data() + 8, &total_len, 4);

    std::size_t off = 12;
    const std::uint32_t jlen = static_cast<std::uint32_t>(json.size());
    const std::uint32_t jtype = 0x4E4F534Au;
    std::memcpy(glb.data() + off, &jlen, 4);
    std::memcpy(glb.data() + off + 4, &jtype, 4);
    std::memcpy(glb.data() + off + 8, json.data(), json.size());
    off += 8 + json.size();

    const std::uint32_t blen = static_cast<std::uint32_t>(bin.size());
    const std::uint32_t btype = 0x004E4942u;
    std::memcpy(glb.data() + off, &blen, 4);
    std::memcpy(glb.data() + off + 4, &btype, 4);
    std::memcpy(glb.data() + off + 8, bin.data(), bin.size());
    return glb;
}

std::vector<std::uint8_t> build_test_glb_quad() {
    // 4 vertices in glTF Y-up space, 2 triangles (6 u16 indices)
    const float positions[12] = {
        -20.0f, -20.0f, 0.0f,
         20.0f, -20.0f, 0.0f,
         20.0f,  20.0f, 0.0f,
        -20.0f,  20.0f, 0.0f,
    };
    const std::uint16_t indices[6] = {0, 1, 2, 0, 2, 3};

    std::vector<std::uint8_t> bin(sizeof(positions) + sizeof(indices), 0);
    std::memcpy(bin.data(), positions, sizeof(positions));
    std::memcpy(bin.data() + sizeof(positions), indices, sizeof(indices));

    std::string json =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
        "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":12}"
        "],"
        "\"accessors\":["
        "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
        "{\"bufferView\":1,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}"
        "],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}]}";
    return build_custom_glb(json, std::move(bin));
}

void render_colored_text3d_preview(const char* ppm_path) {
    using namespace dolly;
    constexpr UINT W = 960, H = 540;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    const D3D_FEATURE_LEVEL lvl = D3D_FEATURE_LEVEL_11_0;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &lvl, 1,
                                        D3D11_SDK_VERSION, &dev, nullptr, &ctx)),
            "Preview WARP device creation failed");

    D3D11_TEXTURE2D_DESC bb_desc{};
    bb_desc.Width = W;
    bb_desc.Height = H;
    bb_desc.MipLevels = 1;
    bb_desc.ArraySize = 1;
    bb_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bb_desc.SampleDesc.Count = 1;
    bb_desc.Usage = D3D11_USAGE_DEFAULT;
    bb_desc.BindFlags = D3D11_BIND_RENDER_TARGET;

    ID3D11Texture2D* bb = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&bb_desc, nullptr, &bb)), "Preview BB failed");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb, nullptr, &rtv)), "Preview RTV failed");

    D3D11_TEXTURE2D_DESC st_desc = bb_desc;
    st_desc.Usage = D3D11_USAGE_STAGING;
    st_desc.BindFlags = 0;
    st_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&st_desc, nullptr, &staging)), "Preview staging failed");

    std::vector<float> far_depth(W * H, 0.02f);
    D3D11_TEXTURE2D_DESC d_desc{};
    d_desc.Width = W;
    d_desc.Height = H;
    d_desc.MipLevels = 1;
    d_desc.ArraySize = 1;
    d_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    d_desc.SampleDesc.Count = 1;
    d_desc.Usage = D3D11_USAGE_DEFAULT;
    d_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA d_init{far_depth.data(), W * 4, 0};
    ID3D11Texture2D* scene_depth = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&d_desc, &d_init, &scene_depth)), "Preview depth failed");

    custom_mesh_dx11::CpuMesh m_red, m_gold, m_cyan;
    require(custom_mesh_dx11::build_text3d_mesh("CRIMSON", "Impact", 36.0f, 8.0f, 0.8f, m_red),
            "Preview crimson mesh failed");
    require(custom_mesh_dx11::build_text3d_mesh("GOLD 3D", "Impact", 36.0f, 8.0f, 0.8f, m_gold),
            "Preview gold mesh failed");
    require(custom_mesh_dx11::build_text3d_mesh("CYAN FX", "Impact", 36.0f, 8.0f, 0.8f, m_cyan),
            "Preview cyan mesh failed");

    // Perspective-like slightly angled view looking along -X toward Y/Z text plane.
    const float vp[16] = {
        -0.0018f, 0.0110f, 0.0000f, 0.0f,
         0.0004f, 0.0000f, 0.0165f, 0.0f,
         0.0040f, 0.0000f, 0.0000f, 0.5f,
         0.0000f, 0.0000f, 0.0000f, 1.0f,
    };
    const float cam_pos[3] = {240.0f, -35.0f, 25.0f};
    const float clear_bg[4] = {0.075f, 0.082f, 0.098f, 1.0f};
    ctx->ClearRenderTargetView(rtv, clear_bg);

    custom_mesh_dx11::ExplicitInstance inst[3]{};
    // Row 0 (top): Crimson Red Lit NPR + subtle warm glow
    inst[0].item.uid = 101;
    inst[0].item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
    inst[0].item.library_index = scene_sandbox::kText3dIndex;
    inst[0].item.position[2] = 38.0f;
    inst[0].item.angles[1] = -10.0f;
    inst[0].item.scale = 1.0f;
    inst[0].mesh.uid = 101;
    inst[0].mesh.mesh_kind = custom_mesh_wire::kMeshKindText3d;
    inst[0].mesh.shader_mode = custom_mesh_wire::kShaderLitNpr;
    inst[0].mesh.flags = custom_mesh_wire::kFlagDoubleSided;
    inst[0].mesh.tint_rgba[0] = 0.95f; inst[0].mesh.tint_rgba[1] = 0.22f;
    inst[0].mesh.tint_rgba[2] = 0.26f; inst[0].mesh.tint_rgba[3] = 1.0f;
    inst[0].mesh.emissive_rgb[0] = 0.95f; inst[0].mesh.emissive_rgb[1] = 0.18f;
    inst[0].mesh.emissive_rgb[2] = 0.22f;
    inst[0].mesh.emissive_intensity = 0.25f;
    inst[0].mesh.roughness = 0.45f;
    inst[0].override_cpu_mesh = &m_red;

    // Row 1 (mid): Gold Unlit with Emissive
    inst[1].item.uid = 102;
    inst[1].item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
    inst[1].item.library_index = scene_sandbox::kText3dIndex;
    inst[1].item.position[2] = 0.0f;
    inst[1].item.angles[1] = 8.0f;
    inst[1].item.scale = 1.0f;
    inst[1].mesh.uid = 102;
    inst[1].mesh.mesh_kind = custom_mesh_wire::kMeshKindText3d;
    inst[1].mesh.shader_mode = custom_mesh_wire::kShaderUnlit;
    inst[1].mesh.flags = custom_mesh_wire::kFlagUnlitOverride | custom_mesh_wire::kFlagDoubleSided;
    inst[1].mesh.tint_rgba[0] = 1.00f; inst[1].mesh.tint_rgba[1] = 0.78f;
    inst[1].mesh.tint_rgba[2] = 0.25f; inst[1].mesh.tint_rgba[3] = 1.0f;
    inst[1].mesh.emissive_rgb[0] = 1.00f; inst[1].mesh.emissive_rgb[1] = 0.65f;
    inst[1].mesh.emissive_rgb[2] = 0.10f;
    inst[1].mesh.emissive_intensity = 0.18f;
    inst[1].override_cpu_mesh = &m_gold;

    // Row 2 (bottom): Cyan Lit NPR
    inst[2].item.uid = 103;
    inst[2].item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
    inst[2].item.library_index = scene_sandbox::kText3dIndex;
    inst[2].item.position[2] = -38.0f;
    inst[2].item.angles[1] = -6.0f;
    inst[2].item.scale = 1.0f;
    inst[2].mesh.uid = 103;
    inst[2].mesh.mesh_kind = custom_mesh_wire::kMeshKindText3d;
    inst[2].mesh.shader_mode = custom_mesh_wire::kShaderLitNpr;
    inst[2].mesh.flags = custom_mesh_wire::kFlagDoubleSided;
    inst[2].mesh.tint_rgba[0] = 0.25f; inst[2].mesh.tint_rgba[1] = 0.78f;
    inst[2].mesh.tint_rgba[2] = 1.00f; inst[2].mesh.tint_rgba[3] = 1.0f;
    inst[2].mesh.emissive_rgb[0] = 0.18f; inst[2].mesh.emissive_rgb[1] = 0.68f;
    inst[2].mesh.emissive_rgb[2] = 1.00f;
    inst[2].mesh.emissive_intensity = 0.20f;
    inst[2].mesh.roughness = 0.40f;
    inst[2].override_cpu_mesh = &m_cyan;

    require(custom_mesh_dx11::render_explicit(
                dev, ctx, rtv, scene_depth, W, H, vp, cam_pos, true, inst, 3) != nullptr,
            "Preview render_explicit failed");

    ctx->CopyResource(staging, bb);
    D3D11_MAPPED_SUBRESOURCE map{};
    require(SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)), "Preview map failed");
    std::ofstream out(ppm_path, std::ios::binary);
    out << "P6\n" << W << " " << H << "\n255\n";
    for (UINT y = 0; y < H; ++y) {
        const auto* row = static_cast<const unsigned char*>(map.pData) + y * map.RowPitch;
        for (UINT x = 0; x < W; ++x)
            out.write(reinterpret_cast<const char*>(row + x * 4), 3);
    }
    out.close();
    ctx->Unmap(staging, 0);

    custom_mesh_dx11::release_gpu();
    release(scene_depth);
    release(staging);
    release(rtv);
    release(bb);
    release(ctx);
    release(dev);
    std::printf("3D Text WARP preview written to %s.\n", ppm_path);
}

}  // namespace

int main(int argc, char** argv) {
    using namespace dolly;
    if (argc == 3 && std::strcmp(argv[1], "--render-preview") == 0) {
        render_colored_text3d_preview(argv[2]);
        return 0;
    }

    // 1. Wire contract & spawnable() invariant
    {
        custom_mesh_wire::WireBlock blk{};
        std::memcpy(blk.header.magic, custom_mesh_wire::kMagic, 8);
        blk.header.sequence = 2;
        blk.header.abi = custom_mesh_wire::kAbi;
        blk.header.count = 1;
        blk.rows[0].uid = 42;
        blk.rows[0].mesh_kind = custom_mesh_wire::kMeshKindText3d;
        blk.rows[0].shader_mode = custom_mesh_wire::kShaderUnlit;
        blk.rows[0].flags = custom_mesh_wire::kFlagUnlitOverride | custom_mesh_wire::kFlagCastFogOcclusion;
        blk.rows[0].tint_rgba[0] = 1.0f;
        blk.rows[0].tint_rgba[1] = 0.8f;
        blk.rows[0].tint_rgba[2] = 0.2f;
        blk.rows[0].tint_rgba[3] = 1.0f;
        blk.rows[0].roughness = 0.55f;
        blk.rows[0].text_size = 24.0f;
        blk.rows[0].text_extrude = 4.0f;
        blk.rows[0].text_bevel = 0.5f;
        std::snprintf(blk.rows[0].font_name, sizeof(blk.rows[0].font_name), "Segoe UI");
        std::snprintf(blk.rows[0].source_text_or_path, sizeof(blk.rows[0].source_text_or_path), "DOLLY");

        custom_mesh_wire::Config cfg{};
        require(custom_mesh_wire::decode(blk, cfg), "DLYMSH01 decode failed");
        require(cfg.count == 1 && cfg.find(42) != nullptr, "DLYMSH01 row lookup failed");

        scene_sandbox::Item cm_item{};
        cm_item.uid = 42;
        cm_item.library_index = scene_sandbox::kCustomMeshIndex;
        cm_item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
        require(!scene_sandbox::spawnable(cm_item),
                "custom_mesh must never be spawnable via engine CreateMesh");

        // 1b. Finding #3: UNC / device / traversal / bad-ext path rejection in decode() & helper
        const char* unsafe_paths[] = {
            "\\\\server\\share\\x.glb",
            "//server/share/x.glb",
            "\\\\?\\C:\\x.glb",
            "\\\\.\\pipe\\x.glb",
            "C:\\meshes\\..\\secret.glb",
            "C:\\meshes\\payload.exe",
            "",
        };
        for (const char* bad : unsafe_paths) {
            require(!custom_mesh_wire::is_safe_mesh_file_path(bad),
                    "is_safe_mesh_file_path accepted unsafe path");
            custom_mesh_wire::WireBlock bad_blk{};
            std::memcpy(bad_blk.header.magic, custom_mesh_wire::kMagic, 8);
            bad_blk.header.sequence = 4;
            bad_blk.header.abi = custom_mesh_wire::kAbi;
            bad_blk.header.count = 1;
            bad_blk.rows[0].uid = 77;
            bad_blk.rows[0].mesh_kind = custom_mesh_wire::kMeshKindFile;
            bad_blk.rows[0].shader_mode = custom_mesh_wire::kShaderLitNpr;
            std::snprintf(bad_blk.rows[0].source_text_or_path,
                          sizeof(bad_blk.rows[0].source_text_or_path), "%s", bad);
            custom_mesh_wire::Config bad_cfg{};
            require(custom_mesh_wire::decode(bad_blk, bad_cfg), "decode header failed");
            require(bad_cfg.count == 0, "decode() failed to reject unsafe file mesh path");
        }
        require(!custom_mesh_wire::is_safe_mesh_file_path(std::string_view("C:\\a\0b.glb", 10)),
                "is_safe_mesh_file_path accepted embedded NUL byte");
        require(custom_mesh_wire::is_safe_mesh_file_path("C:\\meshes\\trophy.GLB"),
                "is_safe_mesh_file_path rejected valid .GLB path");
        require(custom_mesh_wire::is_safe_mesh_file_path("C:/meshes/statue.obj"),
                "is_safe_mesh_file_path rejected valid .obj path");

        // 1c. Finding #4: clear_scene() preserves mesh_cfg across map reload / world drop
        scene_sandbox::Config sb_cfg{};
        sb_cfg.count = 1;
        sb_cfg.items[0] = cm_item;
        custom_mesh_dx11::clear();
        custom_mesh_dx11::update_config(cfg);
        custom_mesh_dx11::submit_scene(sb_cfg);
        require(custom_mesh_dx11::wants_render() && custom_mesh_dx11::active_count() == 1,
                "custom mesh should be active after update_config + submit_scene");
        custom_mesh_dx11::clear_scene();
        require(!custom_mesh_dx11::wants_render() && custom_mesh_dx11::active_count() == 0,
                "clear_scene() should pause rendering while world is unloaded");
        custom_mesh_dx11::submit_scene(sb_cfg);
        require(custom_mesh_dx11::wants_render() && custom_mesh_dx11::active_count() == 1,
                "clear_scene() failed to preserve mesh_cfg across world reload");
        custom_mesh_dx11::clear();
        custom_mesh_dx11::submit_scene(sb_cfg);
        require(!custom_mesh_dx11::wants_render() && custom_mesh_dx11::active_count() == 0,
                "clear() must reset mesh_cfg on bridge disconnect");
        custom_mesh_dx11::clear();
    }

    // 2. Clean-room GLB loader + Finding #5 malformed GLB rejection
    custom_mesh_dx11::CpuMesh glb_mesh;
    {
        const auto glb_bytes = build_test_glb_quad();
        std::string err;
        require(custom_mesh_dx11::load_glb_memory(glb_bytes.data(), glb_bytes.size(), glb_mesh, &err),
                "GLB memory load failed");
        require(glb_mesh.vertices.size() == 4 && glb_mesh.indices.size() == 6,
                "GLB vertex/index count mismatch");

        // 2b. Reject FLOAT (5126) indices accessor
        {
            const float positions[9] = {0, 0, 0, 10, 0, 0, 0, 10, 0};
            const float bad_indices[3] = {0.0f, 1.0f, 2.0f};
            std::vector<std::uint8_t> bin(sizeof(positions) + sizeof(bad_indices), 0);
            std::memcpy(bin.data(), positions, sizeof(positions));
            std::memcpy(bin.data() + sizeof(positions), bad_indices, sizeof(bad_indices));
            const std::string json =
                "{\"asset\":{\"version\":\"2.0\"},"
                "\"buffers\":[{\"byteLength\":48}],"
                "\"bufferViews\":["
                "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
                "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":12}],"
                "\"accessors\":["
                "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
                "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"SCALAR\"}],"
                "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}]}";
            const auto bad_glb = build_custom_glb(json, std::move(bin));
            custom_mesh_dx11::CpuMesh tmp;
            require(!custom_mesh_dx11::load_glb_memory(bad_glb.data(), bad_glb.size(), tmp, &err),
                    "GLB loader must reject FLOAT (5126) indices accessor");
        }

        // 2c. Reject out-of-range vertex index (vi >= v_count) instead of silently skipping
        {
            const float positions[9] = {0, 0, 0, 10, 0, 0, 0, 10, 0};
            const std::uint16_t bad_indices[6] = {0, 1, 2, 0, 1, 9};
            std::vector<std::uint8_t> bin(sizeof(positions) + sizeof(bad_indices), 0);
            std::memcpy(bin.data(), positions, sizeof(positions));
            std::memcpy(bin.data() + sizeof(positions), bad_indices, sizeof(bad_indices));
            const std::string json =
                "{\"asset\":{\"version\":\"2.0\"},"
                "\"buffers\":[{\"byteLength\":48}],"
                "\"bufferViews\":["
                "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
                "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":12}],"
                "\"accessors\":["
                "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
                "{\"bufferView\":1,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}],"
                "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}]}";
            const auto bad_glb = build_custom_glb(json, std::move(bin));
            custom_mesh_dx11::CpuMesh tmp;
            require(!custom_mesh_dx11::load_glb_memory(bad_glb.data(), bad_glb.size(), tmp, &err),
                    "GLB loader must reject out-of-range vertex index");
        }

        // 2d. Reject non-finite vertex position (NaN)
        {
            const float positions[9] = {0.0f, 0.0f, 0.0f, std::nanf(""), 0.0f, 0.0f, 0.0f, 10.0f, 0.0f};
            std::vector<std::uint8_t> bin(sizeof(positions), 0);
            std::memcpy(bin.data(), positions, sizeof(positions));
            const std::string json =
                "{\"asset\":{\"version\":\"2.0\"},"
                "\"buffers\":[{\"byteLength\":36}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
                "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
                "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}]}";
            const auto bad_glb = build_custom_glb(json, std::move(bin));
            custom_mesh_dx11::CpuMesh tmp;
            require(!custom_mesh_dx11::load_glb_memory(bad_glb.data(), bad_glb.size(), tmp, &err),
                    "GLB loader must reject NaN vertex position");
        }

        // 2e. Reject negative / fractional JSON integer offsets
        {
            const float positions[9] = {0, 0, 0, 10, 0, 0, 0, 10, 0};
            std::vector<std::uint8_t> bin(sizeof(positions), 0);
            std::memcpy(bin.data(), positions, sizeof(positions));
            const std::string json =
                "{\"asset\":{\"version\":\"2.0\"},"
                "\"buffers\":[{\"byteLength\":36}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":-4,\"byteLength\":36}],"
                "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
                "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}]}";
            const auto bad_glb = build_custom_glb(json, std::move(bin));
            custom_mesh_dx11::CpuMesh tmp;
            require(!custom_mesh_dx11::load_glb_memory(bad_glb.data(), bad_glb.size(), tmp, &err),
                    "GLB loader must reject negative byteOffset");
        }
    }

    // 3. Clean-room OBJ loader
    custom_mesh_dx11::CpuMesh obj_mesh;
    {
        const char* obj_src =
            "v -40.0 -40.0 0.0\n"
            "v  40.0 -40.0 0.0\n"
            "v  40.0  40.0 0.0\n"
            "v -40.0  40.0 0.0\n"
            "f 1 2 3 4\n";
        std::string err;
        require(custom_mesh_dx11::load_obj_memory(obj_src, obj_mesh, &err), "OBJ load failed");
        require(obj_mesh.vertices.size() == 4 && obj_mesh.indices.size() == 6,
                "OBJ quad fan triangulation mismatch");
    }

    // 4. Procedural 3D Text mesh
    custom_mesh_dx11::CpuMesh text_mesh;
    {
        require(custom_mesh_dx11::build_text3d_mesh("HI", "Segoe UI", 36.0f, 6.0f, 0.8f, text_mesh),
                "3D Text mesh build failed");
        require(text_mesh.vertices.size() >= 12 && text_mesh.indices.size() >= 12,
                "3D Text produced too few triangles");
    }

    // 5. Real DX11 WARP rendering: depth occlusion, effective_depth write-out, Lit vs Unlit
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    const D3D_FEATURE_LEVEL lvl = D3D_FEATURE_LEVEL_11_0;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &lvl, 1,
                                        D3D11_SDK_VERSION, &dev, nullptr, &ctx)),
            "D3D11 WARP device creation failed");

    constexpr UINT W = 64, H = 64;
    D3D11_TEXTURE2D_DESC bb_desc{};
    bb_desc.Width = W;
    bb_desc.Height = H;
    bb_desc.MipLevels = 1;
    bb_desc.ArraySize = 1;
    bb_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bb_desc.SampleDesc.Count = 1;
    bb_desc.Usage = D3D11_USAGE_DEFAULT;
    bb_desc.BindFlags = D3D11_BIND_RENDER_TARGET;

    ID3D11Texture2D* bb = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&bb_desc, nullptr, &bb)), "Create backbuffer failed");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb, nullptr, &rtv)), "Create RTV failed");

    D3D11_TEXTURE2D_DESC st_desc = bb_desc;
    st_desc.Usage = D3D11_USAGE_STAGING;
    st_desc.BindFlags = 0;
    st_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* bb_staging = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&st_desc, nullptr, &bb_staging)), "Create staging failed");

    // Scene depth buffer (R32_TYPELESS) with near wall (z = 0.8 in reverse-Z) on left half (x < 32),
    // far sky/background (z = 0.1 in reverse-Z) on right half (x >= 32).
    std::vector<float> init_depth(W * H, 0.1f);
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W / 2; ++x)
            init_depth[y * W + x] = 0.8f;

    D3D11_TEXTURE2D_DESC d_desc{};
    d_desc.Width = W;
    d_desc.Height = H;
    d_desc.MipLevels = 1;
    d_desc.ArraySize = 1;
    d_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    d_desc.SampleDesc.Count = 1;
    d_desc.Usage = D3D11_USAGE_DEFAULT;
    d_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA d_init{init_depth.data(), W * 4, 0};
    ID3D11Texture2D* scene_depth = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&d_desc, &d_init, &scene_depth)), "Create scene depth failed");

    D3D11_TEXTURE2D_DESC dst_desc = d_desc;
    dst_desc.Usage = D3D11_USAGE_STAGING;
    dst_desc.BindFlags = 0;
    dst_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* depth_staging = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&dst_desc, nullptr, &depth_staging)),
            "Create depth staging failed");

    auto read_rgba = [&](UINT x, UINT y, std::uint8_t out[4]) {
        ctx->CopyResource(bb_staging, bb);
        D3D11_MAPPED_SUBRESOURCE map{};
        require(SUCCEEDED(ctx->Map(bb_staging, 0, D3D11_MAP_READ, 0, &map)), "Map bb failed");
        const auto* row = static_cast<const std::uint8_t*>(map.pData) + y * map.RowPitch;
        for (int c = 0; c < 4; ++c)
            out[c] = row[x * 4 + c];
        ctx->Unmap(bb_staging, 0);
    };

    auto read_depth = [&](ID3D11Texture2D* tex, UINT x, UINT y) -> float {
        ctx->CopyResource(depth_staging, tex);
        D3D11_MAPPED_SUBRESOURCE map{};
        require(SUCCEEDED(ctx->Map(depth_staging, 0, D3D11_MAP_READ, 0, &map)), "Map depth failed");
        const auto* row =
            reinterpret_cast<const float*>(static_cast<const std::uint8_t*>(map.pData) + y * map.RowPitch);
        const float val = row[x];
        ctx->Unmap(depth_staging, 0);
        return val;
    };

    // Orthographic row-major ViewProj mapping world (x in [-50,50], y in [-50,50], z=0) -> NDC (x/50, y/50, 0.5)
    const float view_proj[16] = {
        0.02f, 0.0f,  0.0f,  0.0f,
        0.0f,  0.02f, 0.0f,  0.0f,
        0.0f,  0.0f,  0.01f, 0.5f,
        0.0f,  0.0f,  0.0f,  1.0f,
    };
    const float cam_pos[3] = {0.0f, 0.0f, 200.0f};
    const float clear_bg[4] = {0.05f, 0.05f, 0.08f, 1.0f};

    // Case A: Unlit OBJ quad spanning [-40..40] at depth 0.5 in reverse-Z.
    // Left half (x=16, depth 0.8) MUST occlude the quad; right half (x=48, depth 0.1) MUST draw and update effective_depth to 0.5!
    ctx->ClearRenderTargetView(rtv, clear_bg);
    custom_mesh_dx11::ExplicitInstance inst{};
    inst.item.uid = 10;
    inst.item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
    inst.item.library_index = scene_sandbox::kCustomMeshIndex;
    inst.item.scale = 1.0f;
    inst.mesh.uid = 10;
    inst.mesh.mesh_kind = custom_mesh_wire::kMeshKindFile;
    inst.mesh.shader_mode = custom_mesh_wire::kShaderUnlit;
    inst.mesh.flags = custom_mesh_wire::kFlagUnlitOverride | custom_mesh_wire::kFlagDoubleSided;
    inst.mesh.tint_rgba[0] = 0.85f;
    inst.mesh.tint_rgba[1] = 0.35f;
    inst.mesh.tint_rgba[2] = 0.15f;
    inst.mesh.tint_rgba[3] = 1.0f;
    inst.mesh.emissive_rgb[0] = 0.0f;
    inst.mesh.emissive_rgb[1] = 0.25f;
    inst.mesh.emissive_rgb[2] = 0.0f;
    inst.mesh.emissive_intensity = 1.0f;
    inst.override_cpu_mesh = &obj_mesh;

    ID3D11Texture2D* eff_depth = custom_mesh_dx11::render_explicit(
        dev, ctx, rtv, scene_depth, W, H, view_proj, cam_pos, true, &inst, 1);
    require(eff_depth != nullptr, "render_explicit Unlit returned null effective_depth");

    std::uint8_t px_left[4]{}, px_right_unlit[4]{};
    read_rgba(16, 32, px_left);
    read_rgba(48, 32, px_right_unlit);
    const std::uint8_t bg_r = static_cast<std::uint8_t>(std::lround(clear_bg[0] * 255.0f));
    require(px_left[0] == bg_r, "Near wall failed to occlude custom mesh on left half!");
    require(px_right_unlit[0] > 190 && px_right_unlit[1] > 120,
            "Unlit custom mesh did not draw bright tint+emissive on right half!");

    const float d_left = read_depth(eff_depth, 16, 32);
    const float d_right = read_depth(eff_depth, 48, 32);
    require(std::fabs(d_left - 0.8f) < 1e-3f, "effective_depth modified occluded left pixel!");
    require(std::fabs(d_right - 0.5f) < 1e-2f,
            "effective_depth did not write custom mesh depth (0.5) on visible right pixel!");

    // Case B: Lit NPR mode vs Unlit mode pixel difference (flip quad normal downward away from sun)
    ctx->ClearRenderTargetView(rtv, clear_bg);
    custom_mesh_dx11::CpuMesh dark_face = obj_mesh;
    for (auto& v : dark_face.vertices) {
        v.normal[0] = 0.0f;
        v.normal[1] = 0.0f;
        v.normal[2] = -1.0f;
    }
    inst.mesh.shader_mode = custom_mesh_wire::kShaderLitNpr;
    inst.mesh.flags = custom_mesh_wire::kFlagDoubleSided;
    inst.mesh.emissive_intensity = 0.0f;
    inst.mesh.roughness = 0.65f;
    inst.override_cpu_mesh = &dark_face;

    ID3D11Texture2D* eff_lit = custom_mesh_dx11::render_explicit(
        dev, ctx, rtv, scene_depth, W, H, view_proj, cam_pos, true, &inst, 1);
    require(eff_lit != nullptr, "render_explicit Lit NPR failed");
    std::uint8_t px_right_lit[4]{};
    read_rgba(48, 32, px_right_lit);
    require(px_right_lit[0] > bg_r, "Lit NPR mesh failed to draw");
    require(px_right_lit[0] + 20 < px_right_unlit[0],
            "Lit NPR vs Unlit did not produce distinct shading difference!");

    // Case C: Render procedural 3D Text mesh on WARP (oriented along Y/Z, view along -X)
    ctx->ClearRenderTargetView(rtv, clear_bg);
    const float vp_text[16] = {
        0.0f,  0.025f, 0.0f,   0.0f,
        0.0f,  0.0f,   0.025f, 0.0f,
        0.01f, 0.0f,   0.0f,   0.5f,
        0.0f,  0.0f,   0.0f,   1.0f,
    };
    const float cam_text[3] = {200.0f, 0.0f, 0.0f};
    custom_mesh_dx11::ExplicitInstance t_inst{};
    t_inst.item.uid = 11;
    t_inst.item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
    t_inst.item.library_index = scene_sandbox::kText3dIndex;
    t_inst.item.scale = 1.0f;
    t_inst.mesh.uid = 11;
    t_inst.mesh.mesh_kind = custom_mesh_wire::kMeshKindText3d;
    t_inst.mesh.shader_mode = custom_mesh_wire::kShaderUnlit;
    t_inst.mesh.flags = custom_mesh_wire::kFlagUnlitOverride | custom_mesh_wire::kFlagDoubleSided;
    t_inst.mesh.tint_rgba[0] = 0.2f;
    t_inst.mesh.tint_rgba[1] = 0.9f;
    t_inst.mesh.tint_rgba[2] = 0.95f;
    t_inst.mesh.tint_rgba[3] = 1.0f;
    t_inst.override_cpu_mesh = &text_mesh;

    // Far clear depth across entire 64x64 frame so 3D Text is fully visible
    std::vector<float> far_depth(W * H, 0.05f);
    D3D11_SUBRESOURCE_DATA fd_init{far_depth.data(), W * 4, 0};
    ID3D11Texture2D* clear_depth = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&d_desc, &fd_init, &clear_depth)),
            "Create far depth failed");

    ID3D11Texture2D* eff_t3d = custom_mesh_dx11::render_explicit(
        dev, ctx, rtv, clear_depth, W, H, vp_text, cam_text, true, &t_inst, 1);
    require(eff_t3d != nullptr, "render_explicit 3D Text failed");

    // Verify at least 40 pixels were shaded cyan (non-white: R < 110, G > 150, B > 160).
    ctx->CopyResource(bb_staging, bb);
    D3D11_MAPPED_SUBRESOURCE tmap{};
    require(SUCCEEDED(ctx->Map(bb_staging, 0, D3D11_MAP_READ, 0, &tmap)), "Map 3D Text bb failed");
    int lit_pixels = 0;
    for (UINT y = 0; y < H; ++y) {
        const auto* row = static_cast<const std::uint8_t*>(tmap.pData) + y * tmap.RowPitch;
        for (UINT x = 0; x < W; ++x)
            if (row[x * 4 + 0] < 110 && row[x * 4 + 1] > 150 && row[x * 4 + 2] > 160)
                ++lit_pixels;
    }
    ctx->Unmap(bb_staging, 0);
    require(lit_pixels >= 40, "3D Text mesh did not render true non-white cyan tint!");

    // Case D (Finding #12): outline_width > 0 visibly darkens grazing silhouette pixels
    {
        custom_mesh_dx11::CpuMesh grazing_quad = obj_mesh;
        for (auto& v : grazing_quad.vertices) {
            v.normal[0] = 0.94f;
            v.normal[1] = 0.0f;
            v.normal[2] = 0.341174f;  // ndotv ~ 0.34 with camera along +Z
        }
        custom_mesh_dx11::ExplicitInstance o_inst{};
        o_inst.item.uid = 12;
        o_inst.item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
        o_inst.item.library_index = scene_sandbox::kCustomMeshIndex;
        o_inst.item.scale = 1.0f;
        o_inst.mesh.uid = 12;
        o_inst.mesh.mesh_kind = custom_mesh_wire::kMeshKindFile;
        o_inst.mesh.shader_mode = custom_mesh_wire::kShaderUnlit;
        o_inst.mesh.flags = custom_mesh_wire::kFlagUnlitOverride | custom_mesh_wire::kFlagDoubleSided;
        o_inst.mesh.tint_rgba[0] = 0.9f;
        o_inst.mesh.tint_rgba[1] = 0.85f;
        o_inst.mesh.tint_rgba[2] = 0.8f;
        o_inst.mesh.tint_rgba[3] = 1.0f;
        o_inst.mesh.outline_width = 0.0f;
        o_inst.override_cpu_mesh = &grazing_quad;

        ctx->ClearRenderTargetView(rtv, clear_bg);
        require(custom_mesh_dx11::render_explicit(
                    dev, ctx, rtv, clear_depth, W, H, view_proj, cam_pos, true, &o_inst, 1) != nullptr,
                "render_explicit outline=0 failed");
        std::uint8_t px_no_outline[4]{};
        read_rgba(32, 32, px_no_outline);

        o_inst.mesh.outline_width = 3.0f;
        ctx->ClearRenderTargetView(rtv, clear_bg);
        require(custom_mesh_dx11::render_explicit(
                    dev, ctx, rtv, clear_depth, W, H, view_proj, cam_pos, true, &o_inst, 1) != nullptr,
                "render_explicit outline=3 failed");
        std::uint8_t px_with_outline[4]{};
        read_rgba(32, 32, px_with_outline);
        require(px_no_outline[0] > 200 && px_with_outline[0] + 100 < px_no_outline[0],
                "outline_width > 0 did not darken silhouette pixel!");
    }

    // Case E (Finding #13): explicit sub-rect D3D11_VIEWPORT clips rasterization & depth to sub-rect
    {
        ctx->ClearRenderTargetView(rtv, clear_bg);
        D3D11_VIEWPORT sub_vp{};
        sub_vp.TopLeftX = 16.0f;
        sub_vp.TopLeftY = 16.0f;
        sub_vp.Width = 32.0f;
        sub_vp.Height = 32.0f;
        sub_vp.MinDepth = 0.0f;
        sub_vp.MaxDepth = 1.0f;

        custom_mesh_dx11::ExplicitInstance vp_inst{};
        vp_inst.item.uid = 13;
        vp_inst.item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
        vp_inst.item.library_index = scene_sandbox::kCustomMeshIndex;
        vp_inst.item.scale = 1.0f;
        vp_inst.mesh.uid = 13;
        vp_inst.mesh.mesh_kind = custom_mesh_wire::kMeshKindFile;
        vp_inst.mesh.shader_mode = custom_mesh_wire::kShaderUnlit;
        vp_inst.mesh.flags = custom_mesh_wire::kFlagUnlitOverride | custom_mesh_wire::kFlagDoubleSided;
        vp_inst.mesh.tint_rgba[0] = 0.2f;
        vp_inst.mesh.tint_rgba[1] = 0.95f;
        vp_inst.mesh.tint_rgba[2] = 0.3f;
        vp_inst.mesh.tint_rgba[3] = 1.0f;
        vp_inst.override_cpu_mesh = &obj_mesh;

        ID3D11Texture2D* eff_vp = custom_mesh_dx11::render_explicit(
            dev, ctx, rtv, clear_depth, W, H, view_proj, cam_pos, true, &vp_inst, 1,
            nullptr, 0, nullptr, &sub_vp);
        require(eff_vp != nullptr, "render_explicit sub-rect viewport failed");

        std::uint8_t px_in[4]{}, px_out_tl[4]{}, px_out_br[4]{};
        read_rgba(32, 32, px_in);
        read_rgba(8, 8, px_out_tl);
        read_rgba(56, 56, px_out_br);
        require(px_in[1] > 200, "Sub-rect viewport failed to shade interior pixel");
        require(px_out_tl[0] == bg_r && px_out_br[0] == bg_r,
                "Sub-rect viewport bled outside viewport bounds!");
        require(std::fabs(read_depth(eff_vp, 32, 32) - 0.5f) < 1e-2f,
                "Sub-rect viewport did not write interior depth");
        require(std::fabs(read_depth(eff_vp, 8, 8) - 0.05f) < 1e-3f,
                "Sub-rect viewport modified depth outside viewport bounds!");
    }

    custom_mesh_dx11::release_gpu();
    release(clear_depth);
    release(depth_staging);
    release(scene_depth);
    release(bb_staging);
    release(rtv);
    release(bb);
    release(ctx);
    release(dev);
    std::puts("custom_mesh_warp_tests: PASSED");
    return 0;
}
