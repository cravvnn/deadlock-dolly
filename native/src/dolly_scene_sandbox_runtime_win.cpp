#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "MinHook.h"
#include "dolly_anim_timeline.hpp"
#include "dolly_anim_layers.hpp"
#include "dolly_dense_anim.hpp"
#include "dolly_editor.hpp"
#include "dolly_stage_constraints.hpp"
#include "dolly_blocking_overlay.hpp"
#include "dolly_clip_service.hpp"
#include "dolly_rig_appearance.hpp"
#include "dolly_rig_cloth.hpp"
#include "dolly_rig_expressions.hpp"
#include "dolly_rig_ik.hpp"
#include "dolly_rig_morphs.hpp"
#include "dolly_hero_relight_dx11.hpp"
#include "dolly_custom_mesh_dx11.hpp"
#include "dolly_light_mount.hpp"
#include "dolly_map_edit_runtime.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_weather_runtime.hpp"

namespace dolly::scene_sandbox_runtime {
namespace {
using scene_sandbox::Config;
using scene_sandbox::Item;
using scene_sandbox::LiveItem;
using scene_sandbox::LiveState;
using scene_sandbox::Plan;

// Reviewed scenesystem.dll layouts (6905 shifted .text +0xB0/+0xF0/+0x100 and
// .data +0x40 relative to 6883-6899 while keeping vtables at the same RVAs).
constexpr unsigned char kMeshMaskSetterBytes6883[] = {
    0x49, 0x83, 0xFF, 0xFF, 0x75, 0x2A, 0x48, 0x8B, 0x83, 0xC0, 0x00, 0x00, 0x00, 0xC6,
    0x83, 0xAF, 0x00, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x07, 0x4C, 0x89, 0xB8,
    0x20, 0x04, 0x00, 0x00, 0x4C, 0x8B, 0x7C, 0x24, 0x60, 0x48, 0x81, 0xC4, 0x80, 0x00,
    0x00, 0x00, 0x5F, 0x5D, 0x5B, 0xC3, 0x49, 0x8D, 0x47, 0xFF, 0x48, 0x3D, 0xFE, 0x00,
    0x00, 0x00, 0x77, 0x17, 0x44, 0x88, 0xBB, 0xAF, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0x7C,
    0x24, 0x60, 0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00, 0x5F, 0x5D, 0x5B, 0xC3, 0x48,
    0x83, 0xBB, 0xC0, 0x00, 0x00, 0x00, 0x00, 0xC6, 0x83, 0xAF, 0x00, 0x00, 0x00, 0x00,
    0x75, 0x13, 0x48, 0x8B, 0x0D, 0x83, 0xB1, 0x74, 0x00, 0x48, 0x8B, 0xD3, 0x48, 0x8B,
    0x01, 0xFF, 0x90, 0xF8, 0x03, 0x00, 0x00, 0x48, 0x8B, 0x83, 0xC0, 0x00, 0x00, 0x00,
    0xEB, 0x99};
constexpr unsigned char kMeshMaskSetterBytes6905[] = {
    0x49, 0x83, 0xFF, 0xFF, 0x75, 0x2A, 0x48, 0x8B, 0x83, 0xC0, 0x00, 0x00, 0x00, 0xC6,
    0x83, 0xAF, 0x00, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x07, 0x4C, 0x89, 0xB8,
    0x20, 0x04, 0x00, 0x00, 0x4C, 0x8B, 0x7C, 0x24, 0x60, 0x48, 0x81, 0xC4, 0x80, 0x00,
    0x00, 0x00, 0x5F, 0x5D, 0x5B, 0xC3, 0x49, 0x8D, 0x47, 0xFF, 0x48, 0x3D, 0xFE, 0x00,
    0x00, 0x00, 0x77, 0x17, 0x44, 0x88, 0xBB, 0xAF, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0x7C,
    0x24, 0x60, 0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00, 0x5F, 0x5D, 0x5B, 0xC3, 0x48,
    0x83, 0xBB, 0xC0, 0x00, 0x00, 0x00, 0x00, 0xC6, 0x83, 0xAF, 0x00, 0x00, 0x00, 0x00,
    0x75, 0x13, 0x48, 0x8B, 0x0D, 0xD3, 0xB0, 0x74, 0x00, 0x48, 0x8B, 0xD3, 0x48, 0x8B,
    0x01, 0xFF, 0x90, 0xF8, 0x03, 0x00, 0x00, 0x48, 0x8B, 0x83, 0xC0, 0x00, 0x00, 0x00,
    0xEB, 0x99};
constexpr unsigned char kSceneFlexGateBytes6883[] = {
    0x48, 0x8B, 0x0D, 0x5D, 0x9B, 0x87, 0x00, 0x44, 0x8B, 0xF0, 0x80, 0x79,
    0x58, 0x00, 0x74, 0x14, 0xF6, 0x43, 0x6F, 0x04, 0x74, 0x0E, 0x41, 0x83,
    0xBF, 0x08, 0x01, 0x00, 0x00, 0x00, 0x7E, 0x04, 0xB1, 0x01, 0xEB, 0x02};
constexpr unsigned char kSceneFlexGateBytes6905[] = {
    0x48, 0x8B, 0x0D, 0xED, 0x9A, 0x87, 0x00, 0x44, 0x8B, 0xF0, 0x80, 0x79,
    0x58, 0x00, 0x74, 0x14, 0xF6, 0x43, 0x6F, 0x04, 0x74, 0x0E, 0x41, 0x83,
    0xBF, 0x08, 0x01, 0x00, 0x00, 0x00, 0x7E, 0x04, 0xB1, 0x01, 0xEB, 0x02};
struct SceneSystemLayout {
    std::uintptr_t singleton;
    std::uintptr_t vtable;
    std::uintptr_t world_destroy;
    std::uintptr_t all_worlds_count;
    std::uintptr_t all_worlds_array;
    std::uintptr_t light_bounds;
    std::uintptr_t create_object_slot;
    std::uintptr_t delete_object_slot;
    std::uintptr_t set_bounds_slot;
    std::uintptr_t create_light_slot;
    std::uintptr_t sync_flags_slot;
    std::uintptr_t create_barn_slot;
    std::uintptr_t attributes_slot;
    std::uintptr_t attribute_sync_slot;
    std::uintptr_t object_bounds;
    std::uintptr_t mesh_mask_getter;
    std::uintptr_t mesh_mask_setter;
    const unsigned char* mesh_mask_setter_bytes;
    std::size_t mesh_mask_setter_size;
    std::uintptr_t flex_gate;
    const unsigned char* flex_gate_bytes;
    std::size_t flex_gate_size;
    std::uintptr_t flex_producer;
    std::uintptr_t flex_fetch1;
    std::uintptr_t morph_set_count;
};
constexpr SceneSystemLayout kSceneLayouts[] = {
    {0x952EC0, 0x61E808, 0x14CCF0, 0x955338, 0x955340, 0xCEC30, 0x0D8F20, 0x0DA780, 0x0D8890,
     0x0D3290, 0x0DBE10, 0x0D3780, 0x0D6FA0, 0x0DBC10, 0x04E720, 0x04E790, 0x17FE22,
     kMeshMaskSetterBytes6905, sizeof(kMeshMaskSetterBytes6905), 0x569AC, kSceneFlexGateBytes6905,
     sizeof(kSceneFlexGateBytes6905), 0x5D155, 0x4DEA5D, 0x4DDF50},
    {0x952E80, 0x61E808, 0x14CC00, 0x9552F8, 0x955300, 0xCEB40, 0x0D8E30, 0x0DA690, 0x0D87A0,
     0x0D31A0, 0x0DBD20, 0x0D3690, 0x0D6EB0, 0x0DBB20, 0x04E670, 0x04E6E0, 0x17FD32,
     kMeshMaskSetterBytes6883, sizeof(kMeshMaskSetterBytes6883), 0x568FC, kSceneFlexGateBytes6883,
     sizeof(kSceneFlexGateBytes6883), 0x5D0A5, 0x4DE95D, 0x4DDE50},
};
const SceneSystemLayout* gSceneLayout = &kSceneLayouts[0];
constexpr std::uint32_t kSceneImageSize = 0x009C3000;
constexpr std::uint32_t kResourceImageSize = 0x000A4000;
constexpr std::uint32_t kMeshImageSize = 0x0021E000;
constexpr std::uintptr_t kResourceSingleton = 0x971C0;
constexpr std::uintptr_t kResourceVtable = 0x6BC58;
constexpr std::uintptr_t kMeshVtable = 0x157968;
constexpr std::uintptr_t kSceneWorldVtable = 0x622440;
constexpr std::uintptr_t kResourceNameInit = 0x382A0;
constexpr std::uintptr_t kMeshBounds = 0xA3B0;
constexpr std::uintptr_t kResourceRequestGroupSlot = 0x1F070;
constexpr std::uintptr_t kResourceDestroyManifestSlot = 0x1F200;
constexpr std::uintptr_t kResourceBlockingLoadSlot = 0x1AF90;
constexpr std::uintptr_t kResourceStatusNameSlot = 0x1B920;
constexpr std::uintptr_t kResourceHandleSlot = 0x1AB50;
constexpr std::uintptr_t kMeshCreateSceneObjectSlot = 0x285B0;
constexpr std::size_t kSlotCreateObject = 11;
constexpr std::size_t kSlotDeleteObject = 16;
constexpr std::size_t kSlotSetBounds = 28;
constexpr std::size_t kSlotCreateLight = 38;
constexpr std::size_t kSlotSyncFlags = 141;
constexpr std::size_t kResourceSlotRequestGroup = 22;
constexpr std::size_t kResourceSlotDestroyManifest = 25;
constexpr std::size_t kResourceSlotBlockingLoad = 40;
constexpr std::size_t kResourceSlotStatusName = 51;
constexpr std::size_t kResourceSlotHandle = 79;
constexpr std::size_t kMeshSlotCreateSceneObject = 19;
constexpr std::uintptr_t kSceneBarnVtable = 0x61AF18;
constexpr std::size_t kSlotCreateBarn = 37;
constexpr std::size_t kSlotAttributes = 127;
constexpr std::size_t kSlotAttributeSync = 138;
constexpr unsigned char kSceneObjectBoundsPrologue[] = {
    0x48, 0x89, 0x7C, 0x24, 0x10, 0x55, 0x48, 0x8D, 0x6C,
    0x24, 0xA9, 0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00};
constexpr std::size_t kObjectMeshMaskByte = 0xAF;
constexpr std::size_t kAttributesMeshMask = 0x420;
constexpr unsigned char kMeshMaskGetterBytes[] = {
    0x0F, 0xB6, 0x87, 0xAF, 0x00, 0x00, 0x00, 0x84, 0xC0, 0x75, 0x1C, 0x48, 0x8B,
    0x87, 0xC0, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x09, 0x48, 0x8B, 0x80,
    0x20, 0x04, 0x00, 0x00, 0xEB, 0x07, 0x48, 0xC7, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr const char* kMeshSystemSha256s[] = {
    // Build 6905 (byte-identical flex alloc/count bodies at 0x266E5 / 0x39F60).
    "0901b78f9af5c66e3c60fb1d323fc4b41b91a34fd07ec2e44b7a6d1a9caa72cb",
    // Build 6899 (byte-identical flex alloc/count bodies at 0x266E5 / 0x39F60).
    "9f6f2e301ba15faf2e59503395dcd8d3324b7a21a7cf5d2eddea354a14314065",
    // Build 6897 (byte-identical flex alloc/count bodies at 0x266E5 / 0x39F60).
    "50b3729f152eb92847919ab1a426ea2301945dd1e6be61862f848132f0414a8d",
    "ed5b0842c4edc23279212ee5f732effddc2957a22e0ecb60a0d3bd4c18538a17",
};
constexpr std::uintptr_t kMeshFlexAlloc = 0x266E5;
constexpr std::uintptr_t kMeshFlexCount = 0x39F60;
constexpr std::size_t kModelFlexCount = 0x320;
constexpr std::size_t kModelFlexControllers = 0x328;
constexpr std::size_t kObjectFlexCount = 0x108;
constexpr std::size_t kObjectFlexValues = 0x110;
constexpr std::size_t kFlexControllerName = 0x00;
constexpr std::size_t kFlexControllerMin = 0x10;
constexpr std::size_t kFlexControllerMax = 0x14;
constexpr std::size_t kFlexNameBytes = 128;
// meshsystem+0x266E5: count = 0x39F60(model, 1); resize obj+0x108; memset
// obj+0x110 to count * 4 zero bytes.
constexpr unsigned char kMeshFlexAllocBytes[] = {
    0xBA, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xCD, 0xE8, 0x6E, 0x38, 0x01,
    0x00, 0x48, 0x63, 0xF8, 0x85, 0xC0, 0x74, 0x3C, 0x8B, 0x93, 0x08, 0x01,
    0x00, 0x00, 0x44, 0x8B, 0xC7, 0x44, 0x2B, 0xC2, 0x45, 0x85, 0xC0, 0x7E,
    0x0E, 0x48, 0x8D, 0x8B, 0x08, 0x01, 0x00, 0x00, 0xE8, 0xDA, 0x30, 0xFF,
    0xFF, 0xEB, 0x08, 0x79, 0x06, 0x89, 0xBB, 0x08, 0x01, 0x00, 0x00, 0x48,
    0x8B, 0x8B, 0x10, 0x01, 0x00, 0x00, 0x4C, 0x8B, 0xC7, 0x49, 0xC1, 0xE0,
    0x02, 0x33, 0xD2, 0xE8, 0xDB, 0xF1, 0x10, 0x00};
// meshsystem+0x39F60: the model's counts by kind (1: [model+0x320]).
constexpr unsigned char kMeshFlexCountBytes[] = {
    0x85, 0xD2, 0x74, 0x27, 0x83, 0xEA, 0x01, 0x74, 0x1B, 0x83, 0xFA, 0x01,
    0x75, 0x13, 0x48, 0x8B, 0x81, 0x50, 0x03, 0x00, 0x00, 0x48, 0x85, 0xC0,
    0x74, 0x07, 0x8B, 0x80, 0x28, 0x02, 0x00, 0x00, 0xC3, 0x33, 0xC0, 0xC3,
    0x8B, 0x81, 0x20, 0x03, 0x00, 0x00, 0xC3, 0x8B, 0x81, 0x78, 0x01, 0x00,
    0x00, 0xC3};
// scenesystem flex_producer: the producer hands obj+0x108 / obj+0x110 to the
// flex-rule VM.
constexpr unsigned char kSceneFlexProducerBytes[] = {
    0x48, 0x8B, 0x45, 0x28, 0x4C, 0x8B, 0x64, 0x24, 0x48, 0x48, 0x8B, 0x4D,
    0x88, 0x4C, 0x89, 0x74, 0x24, 0x30, 0x4C, 0x8B, 0x74, 0x24, 0x40, 0x44,
    0x8B, 0x80, 0x08, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x90, 0x10, 0x01, 0x00,
    0x00, 0x4C, 0x89, 0x64, 0x24, 0x28, 0x4C, 0x89, 0x74, 0x24, 0x20, 0xE8,
    0x27, 0xEF, 0xFF, 0xFF};
constexpr unsigned char kSceneFlexFetch1Bytes[] = {
    0x83, 0xFF, 0x1F, 0x0F, 0x8F, 0x0E, 0x08, 0x00, 0x00, 0x48, 0x63, 0x46,
    0x04, 0x85, 0xC0, 0x0F, 0x88, 0x02, 0x08, 0x00, 0x00, 0x41, 0x3B, 0xC6,
    0x0F, 0x8D, 0xF9, 0x07, 0x00, 0x00, 0x49, 0x0F, 0xBF, 0x0C, 0x44, 0x85,
    0xC9, 0x0F, 0x88, 0xEC, 0x07, 0x00, 0x00, 0x41, 0x3B, 0xCF, 0x0F, 0x8D,
    0xE3, 0x07, 0x00, 0x00, 0x41, 0x8B, 0x4C, 0x8D, 0x00, 0xFF, 0xC7};
constexpr unsigned char kSceneMorphSetCountBytes[] = {
    0x48, 0x8B, 0x81, 0x88, 0x01, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x75, 0x01,
    0xC3, 0x8B, 0x40, 0x20, 0xC3};
// Optional client CLightObjectDesc normalizer, one exact reviewed client per
// row. Any other client keeps the module gate and uses the pure fallback.
// The same rows optionally carry the reviewed Citadel drop-shadow pair
// (SHADOW_RE_NOTES.md §6): `drop_update` is the client's create-or-refit
// helper (0x651FB0 on 6891) and `drop_destroy` its delete (0x651F00). Zero
// means the pair was not proven live on that build and props keep no street
// shadow.
struct ClientNormalizer {
    const char* hash;
    std::uint32_t image_size;
    std::uintptr_t rva;
    std::uintptr_t drop_update;
    std::uintptr_t drop_destroy;
};
constexpr ClientNormalizer kClientNormalizers[] = {
    // Build 6968: CLightObjectDesc::Normalize and drop-shadow pair verified
    // offline against retail build 6968 client.dll.
    {"a4342879daa2d3665379003f5a557e1fa60032588699b3ec77a223392ef7a5b9", 0x0466A000, 0x23AAB00,
     0x6F3030, 0x6F2850},
    // Build 6965: CLightObjectDesc::Normalize (+0xA0 from 6962, +0xA9420 from
    // 6915, exact masked whole-function match) and drop-shadow pair (+0xF0
    // from 6962, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"e1afea21fd2ad66380e0eef49b1e83e2539b3f2c4776e8f39e11f5b2db089f14", 0x04663000, 0x23A7D10,
     0x6F3040, 0x6F2860},
    // Build 6962: CLightObjectDesc::Normalize (identical to 6961, +0xA9380 from
    // 6915, exact masked whole-function match) and drop-shadow pair (identical
    // to 6961, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"1091679e970517188ee35bb3e0f8efc1dfffe7df0a4ca948b3df8802171f3993", 0x04662000, 0x23A7C70,
     0x6F2F50, 0x6F2770},
    // Build 6961: CLightObjectDesc::Normalize (+0x1E0 from 6960, +0xA9380 from
    // 6915, exact masked whole-function match) and drop-shadow pair (+0x1E0
    // from 6960, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"e65c0eff8c5073b398b28fa44546c80e49bc3df38b9a3b67ac5af250cc3fe571", 0x04662000, 0x23A7C70,
     0x6F2F50, 0x6F2770},
    // Build 6960: CLightObjectDesc::Normalize (+0x4400 from 6959, +0xA91A0 from
    // 6915, exact masked whole-function match) and drop-shadow pair (+0x20
    // from 6959, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"1774b659d9eca955395770ab286a9af784d01a45c6264a2844721d414504f137", 0x04662000, 0x23A7A90,
     0x6F2D70, 0x6F2590},
    // Build 6959: CLightObjectDesc::Normalize (-0x80 from 6956, +0xA4DA0 from
    // 6915, exact masked whole-function match) and drop-shadow pair (-0x20
    // from 6956, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"8e218d0fcb78c2d56eb684cec53d4cc6938417797e8960dd80f8a8c443660583", 0x04659000, 0x23A3690,
     0x6F2D50, 0x6F2570},
    // Build 6956: CLightObjectDesc::Normalize (+0x680 from 6954, +0xA4E20 from
    // 6915, exact masked whole-function match) and drop-shadow pair (+0x90
    // from 6954, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"a90c0374b9f4851a66d96377bd9cc6c19d7b68c0a955af77c8fd4f08475356a5", 0x04659000, 0x23A3710,
     0x6F2D70, 0x6F2590},
    // Build 6954: CLightObjectDesc::Normalize (+0x150 from 6953, +0xA47A0 from
    // 6915, exact masked whole-function match) and drop-shadow pair (-0x20
    // from 6953, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"48a9f41aa34bd93423419d3bb9c45aeaed81846672fb878a2574e2605bd04f50", 0x04659000, 0x23A3090,
     0x6F2CE0, 0x6F2500},
    // Build 6953: CLightObjectDesc::Normalize (+0x460 from 6950, +0xA4650 from
    // 6915, exact masked whole-function match) and drop-shadow pair (+0x460
    // from 6950, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"92bef55f10ac56ed4ec8fedc30467fe60ac171a447f36210d3dade3280aa8417", 0x04659000, 0x23A2F40,
     0x6F2D00, 0x6F2520},
    // Build 6950: CLightObjectDesc::Normalize (+0x15C0 from 6947, +0xA41F0 from
    // 6915, exact masked whole-function match) and drop-shadow pair (+0x1580
    // from 6947, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"d6d5642fc4feb4ee04722ff5489769ebc2d0a726066a4c2c52620ec9f9e07be2", 0x04658000, 0x23A2AE0,
     0x6F28A0, 0x6F20C0},
    // Build 6947: CLightObjectDesc::Normalize (+0x7F0 from 6942, +0xA2C30 from
    // 6915, exact masked whole-function match) and drop-shadow pair (+0xD0
    // from 6942, exact masked .pdata-function matches; prologues and offsets
    // unchanged).
    {"1a023557740453fe734dab1779e4058b6333615966ed059d0ddb2eb050459322", 0x04655000, 0x23A1520,
     0x6F1320, 0x6F0B40},
    // Build 6942: CLightObjectDesc::Normalize (+0x70 from 6940, +0xA2440 from
    // 6915, exact masked whole-function match) and drop-shadow pair (unchanged
    // RVAs from 6938/6940, exact masked .pdata-function matches; prologues and
    // offsets unchanged).
    {"6e6ebc465ca36057ff7e45504c7c263bcd7447b9cf26903c5df4b2f4900d09ec", 0x04654000, 0x23A0D30,
     0x6F1250, 0x6F0A70},
    // Build 6940: CLightObjectDesc::Normalize (+0xA23D0 from 6915, exact masked
    // whole-function match) and drop-shadow pair (+0x92A90 from 6915, exact
    // masked .pdata-function matches; prologues and offsets unchanged).
    {"ef72c5bc46958671e8c7d60aab4e62131f676071167db64aa2cbca6ed71ca7cc", 0x04654000, 0x23A0CC0,
     0x6F1250, 0x6F0A70},
    // Build 6938: CLightObjectDesc::Normalize (+0xA23C0 from 6915, exact masked
    // whole-function match) and drop-shadow pair (+0x92A90 from 6915, exact
    // masked .pdata-function matches; prologues and offsets unchanged).
    {"d51d3ae1b8959c2fd33b28d0b86743b98ea71265b2b4c75f352fc2bdb5604443", 0x04654000, 0x23A0CB0,
     0x6F1250, 0x6F0A70},
    // Build 6915: CLightObjectDesc::Normalize (-0x250 from 6913, exact masked
    // whole-function match) and drop-shadow pair (-0x240 from 6913, exact
    // masked .pdata-function matches; prologues and offsets unchanged).
    {"aec678c43835313cc048d4079173c580f358b3ec5449745ec44c7a4a8d71c4a3", 0x0447E000, 0x22FE8F0,
     0x65E7C0, 0x65DFE0},
    // Build 6913: CLightObjectDesc::Normalize (+0x170 from 6912, exact masked
    // whole-function match) and drop-shadow pair (+0x170 from 6912, exact
    // masked .pdata-function matches; prologues and offsets unchanged).
    {"64f021e1dbead528f175ee20504493d6788c31566e536c9e2df93ef4942a940d", 0x0447F000, 0x22FEB40,
     0x65EA00, 0x65E220},
    // Build 6912: CLightObjectDesc::Normalize (+0x330 from 6911, exact masked
    // whole-function match) and drop-shadow pair (+0x1E0 from 6911, exact
    // masked .pdata-function matches; prologues and offsets unchanged).
    {"38989611a06d0ebc30da95234a3f380474d48d3e136fc4a14070ee7cb05e9246", 0x0447F000, 0x22FE9D0,
     0x65E890, 0x65E0B0},
    // Build 6911: CLightObjectDesc::Normalize (+0x70 from 6909, exact masked
    // whole-function match) and drop-shadow pair (+0x30 from 6909, exact
    // masked .pdata-function matches; prologues and offsets unchanged).
    {"2b603027b603aabf052072979b9a0ce7b37c43967c9816e021619f59ec5c6b24", 0x0447F000, 0x22FE6A0,
     0x65E6B0, 0x65DED0},
    // Build 6909: CLightObjectDesc::Normalize (+0x80 from 6905, exact masked
    // match) and drop-shadow pair (+0x60 from 6905, exact prologues and offsets).
    {"9e03e0fbee0e16d7775f146ef56e5bbd933a6e822038baf69e873da6856da355", 0x0447F000, 0x22FE630,
     0x65E680, 0x65DEA0},
    // Build 6905: CLightObjectDesc::Normalize (+0x2A180 from 6897, exact masked
    // whole-function match) and drop-shadow pair (+0xD1C0 / +0xCA90 from 6897,
    // exact 23/24-byte prologues and +0xF0/+0xFC/+0x108/+0x12C/+0x130 offsets).
    {"c0e68c05a4270f2dc35127465f9a45b508a9687a80c2872066a508a01c3f6380", 0x0447F000, 0x22FE5B0,
     0x65E620, 0x65DE40},
    // Build 6899: CLightObjectDesc::Normalize (-0x60 from 6897, verified at
    // CreateLightObject caller 0xA93451) and drop-shadow pair
    // (unchanged RVAs from 6897, exact 23/24-byte prologues and
    // +0xF0/+0xFC/+0x108/+0x12C/+0x130 offsets).
    {"79958cfe648bf4d5babdc6edcbc43a222e44b70a0c62824b0f5e4635d06daa87", 0x04434000, 0x22D43D0,
     0x651460, 0x6513B0},
    // Build 6897: CLightObjectDesc::Normalize (-0xD80 from 6895, verified at
    // CreateLightObject caller 0xA93451 with identical length 0x273) and
    // drop-shadow pair (-0x1140 from 6895, exact 23/24-byte prologues and
    // +0xF0/+0xFC/+0x108/+0x12C/+0x130 offsets).
    {"961cb643082a9e3d7dc27df93644ed5a7d1f1eb840c6c43e53f0a569bda1c59d", 0x04434000, 0x22D4430,
     0x651460, 0x6513B0},
    // Build 6895: CLightObjectDesc::Normalize (+0x650 from 6894, verified at
    // CreateLightObject caller 0xA944C1 with identical length 0x273) and
    // drop-shadow pair (+0x650 from 6894, exact 23/24-byte prologues and
    // +0xF0/+0xFC/+0x108/+0x12C/+0x130 offsets).
    {"c30a8dba84cf507a2f36c481a65c922d3212eab176d9d144708d33435236f80a", 0x04435000, 0x22D51B0,
     0x6525A0, 0x6524F0},
    // Build 6894: CLightObjectDesc::Normalize (+0x320 from 6891, verified at
    // CreateLightObject caller 0xA93EB1) and drop-shadow pair (-0x60 from 6891,
    // exact 23/24-byte prologues and +0xF0/+0xFC/+0x108/+0x12C/+0x130 offsets).
    {"7a5490594ed1a3a28e91606fef95a1ff4f382a52f89c33abaea154284f483d48", 0x04435000, 0x22D4B60,
     0x651F50, 0x651EA0},
    // Build 6891: the 6883 body relocated by exact masked whole-function match.
    // Drop-shadow pair: the 6890 bodies shifted +0x2D0 (SHADOW_RE_NOTES.md §6.5).
    {"ada7a97b3c50f7566147742d592d9e46ca6196c39ef12736650c7f3c29d4e975", 0x04434000, 0x22D4840,
     0x651FB0, 0x651F00},
    {"404b84b60c7edbbb47ea93d042b78ab0f67e253b092cfa39e3073c02f2b9c28a", 0x04434000, 0x22D4D90,
     0, 0},
    {"f37eb95acf098c1ffde42cae8700000e7ed5f51c0d6235104fcbd4e6e4553050", 0x0443B000, 0x22D7A20,
     0, 0},
    {"7e9e58a80b53e38d1f81dbe7fb075a052fe5d0e3c8c06fb18abbfae88e6095d7", 0x04438000, 0x22D58F0,
     0, 0},
};
// Exact entry bytes of the reviewed pair, checked on top of the file hash.
// 0x651FB0(CShadowDecalSceneObject** slot, CSceneObject* owner, bool character,
// float ground_z, int32 update_limit) and 0x651F00(CShadowDecalSceneObject** slot).
constexpr unsigned char kDropUpdatePrologue[] = {
    0x48, 0x8B, 0xC4, 0x53, 0x55, 0x56, 0x57, 0x41, 0x57, 0x48, 0x81, 0xEC,
    0xA0, 0x00, 0x00, 0x00, 0xF6, 0x82, 0x90, 0x00, 0x00, 0x00, 0x02};
constexpr unsigned char kDropDestroyPrologue[] = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0xD9,
    0x48, 0x85, 0xC0, 0x74, 0x62, 0x83, 0xB8, 0xF8, 0x00, 0x00, 0x00, 0x00};
// CShadowDecalSceneObject +0xF0 is the owner, +0xFC..+0x110 box1 (the world
// projection volume), +0x12C the cached hash of the owner's +0x30 matrix and
// +0x130 the re-render request the update raises when that hash changes.
constexpr std::size_t kDecalOwner = scene_sandbox::kDecalOwner;
constexpr std::size_t kDecalBox1Mins = scene_sandbox::kDecalBox1Mins;
constexpr std::size_t kDecalBox1Maxs = scene_sandbox::kDecalBox1Maxs;
constexpr std::size_t kDecalTransformHash = scene_sandbox::kDecalTransformHash;
constexpr std::size_t kDecalDirty = scene_sandbox::kDecalDirty;

// CSceneObject / CLightObjectDesc field offsets (RE_REPORT.md §2.1, §4.2-4.4).
constexpr std::size_t kObjectFlags = 0x90;
constexpr std::size_t kObjectTypeFlags = 0x98;
constexpr std::size_t kObjectRenderByte = 0xB2;
constexpr std::size_t kObjectWorld = 0xD0;
constexpr std::size_t kObjectOwner = 0xD8;
constexpr std::size_t kObjectLightDesc = 0x100;
constexpr std::size_t kObjectLightPositionA = 0x1D4;
constexpr std::size_t kObjectLightPositionB = 0x1E0;
// CreateLightObject (scene 0xD3248..0xD3260) mirrors desc +0x3D into obj+0x221.
constexpr std::size_t kObjectLightCastShadows = 0x221;
constexpr std::size_t kLightDescCastShadows = 0x3D;
constexpr std::size_t kObjectPropMatrix = 0x30;
constexpr std::size_t kObjectAttributes = 0xC0;
constexpr std::size_t kObjectBarnDesc = 0x110;
// The client raises this byte around every desc rewrite (client 0x139D7B4).
constexpr std::size_t kObjectBarnWriting = 0x270;
constexpr std::size_t kAttributesPendingSync = 0x3F8;
constexpr std::size_t kObjectRenderHiddenBit = 0x10;
constexpr std::uint32_t kNoOwner = 0xFFFFFFFFu;
constexpr std::int32_t kResourceStatusResident = 3;
constexpr std::size_t kResourceRefcount = 0x20;
constexpr std::size_t kResourceNameBytes = 0xE0;
constexpr std::size_t kModelSlots = 96;
constexpr std::size_t kQueueCapacity = 128;
constexpr std::uint32_t kMaxRegistryWorlds = 4096;

// Riggable characters (analysis/scene-sandbox-6883/RIG_RE_NOTES.md). MeshSystem001
// slot 19 resolves its 4th argument through ISceneSystem::GetSceneObjectDesc
// (scene slot 17, meshsystem 0x28345); "AnimatableSceneObjectDesc" yields a
// CSceneAnimatableObject, and meshsystem 0x26670 then sizes the world-space
// bone palette CUtlVector<matrix3x4_t> at obj+0xF0 (count) / obj+0xF8 (data)
// from the model skeleton at model+0x130 (0x3A330 FK, 0x3A0E0 to 3x4).
constexpr const char* kAnimatableDesc = "AnimatableSceneObjectDesc";
constexpr std::size_t kModelSkeleton = 0x130;
// ModelSkeletonData_t vectors ({int32 count; pad; T* data}, 0x18 apart).
constexpr std::size_t kSkeletonNames = 0x30;
constexpr std::size_t kSkeletonParents = 0x48;
constexpr std::size_t kSkeletonPositions = 0x90;
constexpr std::size_t kSkeletonRotations = 0xA8;
constexpr std::size_t kSkeletonScales = 0xC0;
// CSceneAnimatableObject vtable (RTTI .?AVCSceneAnimatableObject@@); a base
// CSceneObject carries scenesystem+0x611198 instead.
constexpr std::uintptr_t kSceneAnimatableVtable = 0x6128F8;
constexpr std::size_t kObjectBoneCount = 0xF0;
constexpr std::size_t kObjectBones = 0xF8;
constexpr std::size_t kRigNameBytes = 64;
// Scene slot 28 SetSceneObjectBounds(scene, obj, mins, maxs) (0x0D87A0, the
// same body on 6883/6889/6890) floors mins and ceils maxs and stores them as two
// 16-byte vectors in the block at [obj+0x20]: mins at +0x00, maxs at +0x10.
// meshsystem 0xA3B0 pushes the bind mesh box through it; a posed character
// reads that box back, unions its posed bone box and pushes the result.
constexpr std::size_t kObjectBoundsBlock = 0x20;
constexpr std::size_t kBoundsBlockMins = 0x00;
constexpr std::size_t kBoundsBlockMaxs = 0x10;

using CreateLightFn = void*(__fastcall*)(void*, const void*, void*);
using DeleteObjectFn = void(__fastcall*)(void*, void*);
using SyncFlagsFn = void(__fastcall*)(void*, void*);
using BoundsRefreshFn = void(__fastcall*)(void*);
using LightBoundsFn = void(__fastcall*)(void*, void*, void*);
using NormalizeFn = void(__fastcall*)(void*, float);
using NameInitFn = bool(__fastcall*)(void*, const char*);
using RequestGroupFn = void*(__fastcall*)(void*, const void*);
using DestroyManifestFn = void(__fastcall*)(void*, void*);
using BlockingLoadFn = void*(__fastcall*)(void*, void*, const void*);
using StatusNameFn = std::int32_t(__fastcall*)(void*, const void*);
using GetHandleFn = void*(__fastcall*)(void*, const void*, bool);
using CreateMeshFn = void*(__fastcall*)(void*, void*, const void*, const char*, std::uint64_t,
                                         std::uint64_t, void*);
using DestroyFn = void(__fastcall*)(void*);
using CreateBarnFn = void*(__fastcall*)(void*, const void*, void*);
using AttributesFn = void*(__fastcall*)(void*, void*);
using AttributeSyncFn = void(__fastcall*)(void*, void*);
using ObjectBoundsFn = void(__fastcall*)(void*);
using SetBoundsFn = void(__fastcall*)(void*, void*, const float*, const float*);
using DropUpdateFn = void(__fastcall*)(void**, void*, bool, float, std::int32_t);
using DropDestroyFn = void(__fastcall*)(void**);
using CreateInterfaceFn = void*(*)(const char*, int*);

struct ResourceManifestLoadDesc {
    std::uint32_t count = 1;
    std::uint32_t pad0 = 0;
    const char** names = nullptr;
    std::uint8_t blocking = 0;
    std::uint8_t immediate = 0;
    std::uint8_t pad1[6]{};
    const char* context = nullptr;
    std::uint8_t priority = 0xFFu;
    std::uint8_t pad2[7]{};
    void* callback = nullptr;
    void* callback_ctx = nullptr;
};
static_assert(sizeof(ResourceManifestLoadDesc) == 0x38, "ResourceManifestLoadDesc size mismatch");

struct LoadSlot {
    std::atomic<std::uint64_t> hash{0};
    std::atomic<std::uint32_t> length{0};
    std::atomic<std::uint32_t> state{0};
    std::atomic<void*> handle{nullptr};
    std::atomic<std::uint32_t> last_used_tick{0};
    void* manifest = nullptr;
    std::uint32_t start_tick = 0;
    std::uint64_t start_ms = 0;
    std::uint64_t manifest_done_ms = 0;
    std::uint64_t failed_ms = 0;
    std::uint8_t retries = 0;
    bool error_fallback = false;
    char path[scene_sandbox::kModelBytes]{};
};
struct RigState {
    rig::Skeleton skeleton;
    rig::Skeleton idle;
    std::vector<rig::Attachment> attach;
    std::vector<rig::BoneClass> classes;
    rig::RigMap map;
    std::vector<rig::Matrix3x4> matrices;
    std::vector<rig::Quat> bind_model_rot;
    std::vector<rig::BoneTransform> bind_model;
    std::shared_ptr<const clip_service::Shape> shape;
    rig::Skeleton clip_pose;
    std::shared_ptr<const clip_service::Prepared> prepared;
    rig::ClipRef applied{};
    double anchor = 0.0;
    std::uint32_t shown_id = 0;
    double shown_time = -1.0;
    bool shown_in_place = false, shown_loop = false, shown_idle = false;
    bool animating = false;
    bool bind_shown = false;
    bool clip_driving_legs = false;
    std::uint32_t solved_tick = ~0u;
    double info_at = -1.0;
    std::shared_ptr<const rig::ConstraintRig> constraints;
    bool constraints_pending = false;
    rig::TwistHistory twist;
    std::uint32_t twist_clip = 0;
    double twist_time = -1.0;
    bool twist_idle = false;
    bool twist_from_timeline = false;
    std::uint32_t twist_revision = 0;
    std::shared_ptr<const rig::ClothRig> cloth;
    std::shared_ptr<const rig::ClothFeModel> cloth_fe;
    rig::ClothState cloth_state;
    double cloth_at = -1.0;
    double cloth_shot_time = -1.0;
    bool cloth_from_shot = false;
    double cloth_anim_time = -1.0;
    bool cloth_from_anim = false;
    std::uint32_t cloth_tick = ~0u;
    std::uint32_t cloth_clip = 0;
    double cloth_time = -1.0;
    bool cloth_idle = false;
    bool cloth_posed = false;
    bool cloth_from_timeline = false;
    std::uint32_t cloth_revision = 0;
    bool cloth_live = false;
    // Cached pre-cloth solved pose so cloth-only idle ticks skip full rig solve.
    std::vector<rig::BoneTransform> pre_cloth_model;
    std::vector<rig::BoneTransform> cloth_scratch;
    rig::BoneTransform pre_cloth_root{};
    bool pre_cloth_idle = false;
    bool pre_cloth_valid = false;
    rig::ExpressionRig expressions;
    rig::Skeleton shaped;
    // Limb IK: the four two-bone chains (mapped once at spawn) and the scratch
    // skeleton a pelvis offset moves.
    rig::IkRig ik;
    rig::Skeleton lifted;
    std::shared_ptr<const rig::MeshGroups> mesh;
    rig::MorphRig morph_rig;
    std::vector<float> morph_weights;
    std::vector<float> morph_scratch;
    bool morph_written = false;
    bool mesh_pending = false;
    bool mesh_spawn_valid = false;
    std::uint64_t mesh_spawn = ~0ull;
    bool mesh_written = false;
    std::uint64_t mesh_applied = 0;
    rig::BoneTransform attach_frames[rig::kAttachPointCount]{};
    std::uint32_t attach_valid = 0;
    rig::BoundMuzzle muzzles[rig::kMuzzleCount]{};
    rig::BoneTransform muzzle_frames[rig::kMuzzleCount]{};
    std::uint32_t muzzle_valid = 0;
    std::uint32_t muzzle_authored = 0;
    std::vector<rig::BoneTransform> world_frames;
    double look_camera[3]{};
    bool look_live = false;
    std::vector<rig::BoneTransform> fade_a, fade_b;
    double anim_shown = -1.0;
    std::uint32_t anim_shown_revision = 0;
    bool anim_shown_idle = false;
    double anim_solved = -1.0;
    std::uint32_t anim_solved_revision = 0;
    std::uint32_t anim_solved_layers_seq = 0;
    std::uint32_t anim_solved_dense_seq = 0;
    bool anim_had_timeline = false;
    bool has_idle() const noexcept { return idle.size() == skeleton.size() && idle.size(); }
};
struct Owned {
    LiveItem state{};
    void* object = nullptr;
    std::shared_ptr<RigState> rig;
    std::array<void*, scene_sandbox::kMaxBarnFrusta> barn{};
    std::uint32_t barn_count = 0;
    void* drop_shadow = nullptr;
    std::int8_t attached_visible = -1;
    // Debounced post-drag shadow-atlas respawn state for moved shadowed lights.
    scene_sandbox::ShadowRefreshState shadow_refresh{};
};

enum class LoadState : std::uint32_t { Empty = 0, Pending = 1, Ready = 2, Failed = 3 };

std::shared_ptr<const Config> gDesired;
std::atomic<bool> gReady{false};
std::atomic<bool> gFatal{false};
std::atomic<std::uint32_t> gLastError{0};
std::atomic<std::uint32_t> gTicks{0};
std::atomic<std::uint32_t> gRejectedRows{0};
std::atomic<std::uint32_t> gWorldReady{0};
std::atomic<std::uint32_t> gPendingItems{0};
std::atomic<std::uint32_t> gSpawnedProps{0};
std::atomic<std::uint32_t> gSpawnedLights{0};
std::atomic<std::uint32_t> gLoadRevision{0};
std::atomic<std::uint32_t> gShutdownRequested{0};
std::atomic<std::uint32_t> gShutdownDone{0};
std::atomic<void*> gObservedWorld{nullptr};
std::atomic<void*> gWorld{nullptr};
std::atomic<std::uint32_t> gWorldGeneration{0};
std::atomic<std::uint32_t> gPlayerHandle{kNoOwner};
std::atomic<std::uint32_t> gLastOwnerHandle{kNoOwner};
std::atomic<void*> gKilledWorld{nullptr};
std::atomic_flag gLock = ATOMIC_FLAG_INIT;
std::atomic_flag gErrorLock = ATOMIC_FLAG_INIT;
char gLastErrorText[192]{};

std::uintptr_t gSceneBase = 0, gResourceBase = 0, gMeshBase = 0, gClientBase = 0;
void* gScene = nullptr;
void* gResource = nullptr;
void* gMesh = nullptr;
void** gSceneVtable = nullptr;
void** gResourceVtable = nullptr;
void** gMeshVtable = nullptr;
CreateLightFn gCreateLight = nullptr;
DeleteObjectFn gDeleteObject = nullptr;
SyncFlagsFn gSyncFlags = nullptr;
BoundsRefreshFn gMeshBounds = nullptr;
LightBoundsFn gLightBounds = nullptr;
SetBoundsFn gSetBounds = nullptr;
NormalizeFn gNormalize = nullptr;
NameInitFn gNameInit = nullptr;
RequestGroupFn gRequestGroup = nullptr;
DestroyManifestFn gDestroyManifest = nullptr;
BlockingLoadFn gBlockingLoad = nullptr;
StatusNameFn gStatusName = nullptr;
GetHandleFn gGetHandle = nullptr;
CreateMeshFn gCreateMesh = nullptr;
DestroyFn gOriginalDestroy = nullptr;
bool gDestroyHooked = false;
CreateBarnFn gCreateBarn = nullptr;
AttributesFn gAttributes = nullptr;
AttributesFn gMeshMaskAttributes = nullptr;
bool gMeshMaskReady = false;
bool gMorphReady = false;
std::atomic<std::uint32_t> gAttachedProps{0};
AttributeSyncFn gAttributeSync = nullptr;
ObjectBoundsFn gObjectBounds = nullptr;
bool gBarnReady = false;
DropUpdateFn gDropUpdate = nullptr;
DropDestroyFn gDropDestroy = nullptr;
std::atomic<std::uint32_t> gDropShadows{0};

std::array<Owned, scene_sandbox::kMaxItems> gLive{};
std::array<LiveItem, scene_sandbox::kMaxItems> gReconcileInput{};
std::size_t gLiveCount = 0;
std::uint32_t gAppliedSequence = 0;
std::uint32_t gAppliedLoadRevision = 0;
std::uint32_t gHandlesGeneration = 0;

struct DragOverride {
    bool active = false;
    std::uint32_t uid = 0;
    float position[3]{};
    float angles[3]{};
    float scale = 1;
};
std::mutex gDragMutex;
DragOverride gDrag;
std::uint64_t gDragRevision = 0;
std::uint64_t gAppliedDragRevision = 0;
struct BoneDragOverride {
    bool active = false;
    std::uint32_t uid = 0;
    std::uint32_t key = 0;
    float angles[3]{};
};
BoneDragOverride gBoneDrag;
std::uint64_t gBoneDragRevision = 0;
std::uint64_t gAppliedBoneDragRevision = 0;
BoneDragOverride gBoneDragLive;
std::uint32_t gBoneDragSolvedUid = 0;
struct IkDragOverride {
    bool active = false;
    std::uint32_t uid = 0;
    rig::Limb limb = rig::Limb::ArmL;
    float target[3]{};
    float roll = 0.0f;
    bool pelvis = false;
    float pelvis_z = 0.0f;
    bool pole_mode = false;
    float pole[3]{};
};
IkDragOverride gIkDrag;
std::uint64_t gIkDragRevision = 0;
std::uint64_t gAppliedIkDragRevision = 0;
IkDragOverride gIkDragLive;
std::uint32_t gIkDragSolvedUid = 0;
struct FaceDragOverride {
    bool active = false;
    std::uint32_t uid = 0;
    std::array<std::int8_t, rig::kDetailCount> details{};
};
FaceDragOverride gFaceDrag;
std::uint64_t gFaceDragRevision = 0;
std::uint64_t gAppliedFaceDragRevision = 0;
FaceDragOverride gFaceDragLive;
std::uint32_t gFaceDragSolvedUid = 0;
struct ClipPreview {
    bool active = false;
    std::uint32_t uid = 0;
    std::uint32_t id = 0;
    float time = -1.0f;
    std::int8_t in_place = -1;
};
ClipPreview gClipPreview;
std::uint64_t gClipPreviewRevision = 0;
ClipPreview gClipPreviewLive;
double gClipPreviewStart = 0.0;
struct DragPreviewRequest {
    bool active = false;
    bool hold = false;
    bool character = false;
    char model[scene_sandbox::kModelBytes]{};
    char wire[scene_sandbox::kModelBytes]{};
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    std::uint32_t stamp = 0;
};
std::mutex gPreviewMutex;
DragPreviewRequest gPreviewRequest;
std::uint64_t gPreviewRevision = 0;
struct DragPreviewLive {
    void* object = nullptr;
    void* world = nullptr;
    char model[scene_sandbox::kModelBytes]{};
    bool character = false;
    bool failed = false;
    bool posed = false;
    bool holding = false;
    double hold_until = 0.0;
    std::uint32_t hold_baseline_uid = 0;
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    std::vector<rig::BoneTransform> model_space;
    std::vector<rig::Matrix3x4> matrices;
};
DragPreviewLive gDragPreview;
std::atomic<std::uint32_t> gPreviewShown{0};
std::atomic<std::uint32_t> gPreviewPosed{0};
constexpr double kPreviewHoldSeconds = 0.5;
constexpr std::uint32_t kPreviewStaleTicks = 90;
constexpr float kPreviewHandoffReach = 48.0f;
std::atomic<double> gReplayTime{0.0};
std::atomic<bool> gReplayMoving{false};
std::atomic<std::uint32_t> gReplayStamp{0};
double gStageTime = 0.0;
double gLastWall = -1.0;
std::atomic<double> gStageTimescale{1.0};
double gLastReplay = -1.0;
double gLastShot = -1.0;
std::mutex gClipMutex;
std::array<ClipStatus, scene_sandbox::kMaxItems> gClipStatus{};
std::atomic<std::uint32_t> gFreezeUid{0};
std::uint32_t gFreezeReadyUid = 0;
std::vector<rig::BoneOverride> gFreezeBones;
std::atomic<std::uint32_t> gClothResetUid{0};
std::atomic<double> gViewCamera[3]{};
std::atomic<double> gViewCameraAngles[3]{};
std::atomic<bool> gViewCameraAnglesSet{false};
std::atomic<std::uint64_t> gViewCameraRevision{0};
std::uint64_t gAppliedCamLightRevision = 0;
std::atomic<std::uint32_t> gViewCameraStamp{0};
std::atomic<bool> gViewCameraSet{false};
constexpr std::uint32_t kViewCameraTicks = 30;
constexpr double kLookResolve = 0.05;
constexpr double kLookHeadHeight = 66.0;

std::array<LoadSlot, kModelSlots> gSlots;

// Animation timeline (DLYANM01). The bridge worker submits the decoded
// timeline; the game thread adopts it, runs its clock and evaluates it. The
// dock's transport (Play / Pause) and a live scrub are overlay state guarded
// by gAnimMutex; the clock the dock draws is published back under it.
std::mutex gAnimMutex;
std::shared_ptr<const anim::Timeline> gAnimDesired;
// DLYCON01 Stage constraints, guarded by gAnimMutex and mirrored on the game thread.
std::shared_ptr<const stage_constraints::Config> gStageConstraintsDesired;
std::shared_ptr<const stage_constraints::Config> gStageConstraints;
std::atomic<std::uint32_t> gStageConstraintsRevision{0};
std::uint32_t gAppliedConstraintsRevision = 0;
std::uint32_t gStageConstraintsShownRevision = 0;
bool gStageConstraintsActive = false;
std::shared_ptr<const speed_curve::Map> gAnimSpeedCurve;
std::atomic<std::uint32_t> gAnimRevision{0};
std::uint32_t gAppliedAnimRevision = 0;
std::shared_ptr<const anim::Timeline> gAnim;
bool gAnimPlaying = false;
bool gAnimClockMoving = false;
bool gAnimScrubbingLive = false;
bool gAnimRestart = false;
bool gAnimLoopRangeActive = false;
double gAnimLoopStart = 0.0;
double gAnimLoopEnd = 0.0;
bool gAnimScrubbing = false;
bool gAnimScrubFx = true;
double gAnimScrubTime = 0.0;
double gAnimScrubDuration = 0.0;
AnimClock gAnimClockOut{};
double gAnimTime = 0.0;
double gAnimShownTime = -1.0;
std::uint32_t gAnimMovesRevision = 0;
std::uint32_t gAnimAdopted = 0;
// The playhead and seek epoch of the publication last adopted: a later
// publication that keeps both (a selection, pose or strip edit) must not pull
// a moving clock back, while an explicit seek or shot switch bumps the epoch.
double gAnimAdoptedPlayhead = 0.0;
std::uint32_t gAnimAdoptedEpoch = 0;
bool gAnimMoves = false;
std::atomic<double> gShotTime{-1.0};
std::atomic<std::uint32_t> gCinemaLookAtUid{0};
std::atomic<std::uint32_t> gCinemaFocusUid{0};
std::atomic<std::uint32_t> gFxTargetUids[kFxTargetCount]{};
bool fx_target(std::uint32_t uid) noexcept {
    for (const auto& target : gFxTargetUids)
        if (target.load(std::memory_order_relaxed) == uid)
            return true;
    return false;
}
std::atomic<std::uint32_t> gShotStamp{0};
struct ClothClock {
    bool shot_live = false;
    double shot = -1.0;
    bool moving = false;
    double replay = 0.0;
    double timescale = 1.0;
};
ClothClock gClothClock{};

// Riggable characters: the last accepted DLYRIG01 pose block and the overlay's
// read-only view of every live rig.
std::shared_ptr<const rig::PoseConfig> gDesiredPose;
std::atomic<std::uint32_t> gPoseRevision{0};
std::uint32_t gAppliedPoseRevision = 0;
std::shared_ptr<const rig::PoseConfig> gAppliedPose;
std::atomic<std::uint32_t> gRiggedCount{0};
std::mutex gRigInfoMutex;
std::array<std::shared_ptr<const RigInfo>, scene_sandbox::kMaxItems> gRigInfos;

void publish_rig_info(std::shared_ptr<const RigInfo> info) noexcept {
    if (!info)
        return;
    std::lock_guard<std::mutex> lock(gRigInfoMutex);
    std::shared_ptr<const RigInfo>* empty = nullptr;
    for (auto& slot : gRigInfos) {
        if (slot && slot->uid == info->uid) {
            slot = std::move(info);
            return;
        }
        if (!slot && !empty)
            empty = &slot;
    }
    if (empty)
        *empty = std::move(info);
}

void erase_rig_info(std::uint32_t uid) noexcept {
    std::lock_guard<std::mutex> lock(gRigInfoMutex);
    for (auto& slot : gRigInfos)
        if (slot && slot->uid == uid)
            slot.reset();
}

void clear_rig_infos() noexcept {
    std::lock_guard<std::mutex> lock(gRigInfoMutex);
    for (auto& slot : gRigInfos)
        slot.reset();
}

void set_error(Error error, const char* text) noexcept {
    gLastError.store(std::uint32_t(error), std::memory_order_relaxed);
    if (gErrorLock.test_and_set(std::memory_order_acquire))
        return;
    std::snprintf(gLastErrorText, sizeof(gLastErrorText), "%s", text ? text : "");
    gErrorLock.clear(std::memory_order_release);
}

std::uint32_t module_image_size(HMODULE module) noexcept {
    if (!module)
        return 0;
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    std::memcpy(&dos, reinterpret_cast<const void*>(base), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew >= 4096)
        return 0;
    std::memcpy(&nt, reinterpret_cast<const void*>(base + dos.e_lfanew), sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        return 0;
    return nt.OptionalHeader.SizeOfImage;
}

bool hash_matches(HMODULE module, const char* expected) noexcept {
    if (!module || !expected)
        return false;
    wchar_t path[MAX_PATH * 2]{};
    if (!GetModuleFileNameW(module, path, DWORD(sizeof(path) / sizeof(path[0]))))
        return false;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32]{};
    char text[65]{};
    std::vector<unsigned char> block(1024 * 1024);
    bool okay = false;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0) {
        DWORD read = 0;
        bool hashed = true;
        for (;;) {
            if (!ReadFile(file, block.data(), DWORD(block.size()), &read, nullptr)) {
                hashed = false;
                break;
            }
            if (!read)
                break;
            if (BCryptHashData(hash, block.data(), read, 0) < 0) {
                hashed = false;
                break;
            }
        }
        if (hashed && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0) {
            static const char digits[] = "0123456789abcdef";
            std::size_t offset = 0;
            for (unsigned char byte : digest) {
                text[offset++] = digits[byte >> 4];
                text[offset++] = digits[byte & 15];
            }
            text[offset] = 0;
            okay = true;
        }
    }
    if (hash)
        BCryptDestroyHash(hash);
    if (algorithm)
        BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    return okay && _stricmp(text, expected) == 0;
}

bool exact_slot(void** vtable, std::size_t slot, std::uintptr_t base,
                std::uintptr_t rva) noexcept {
    return vtable && vtable[slot] == reinterpret_cast<void*>(base + rva);
}

bool plausible_code(std::uintptr_t address) noexcept {
    if (!address)
        return false;
    unsigned char bytes[8]{};
    __try {
        std::memcpy(bytes, reinterpret_cast<const void*>(address), sizeof(bytes));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (bytes[0] == 0xCC || bytes[0] == 0xC3)
        return false;
    bool varied = false;
    for (unsigned char byte : bytes)
        varied |= byte != 0 && byte != 0xCC;
    return varied;
}

bool bytes_match(std::uintptr_t address, const unsigned char* expected,
                 std::size_t size) noexcept {
    if (!address || !expected)
        return false;
    __try {
        return std::memcmp(reinterpret_cast<const void*>(address), expected, size) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool drop_update_offsets_match(std::uintptr_t address) noexcept {
    if (!address)
        return false;
    __try {
        return scene_sandbox::drop_update_offsets_sane(
            reinterpret_cast<const unsigned char*>(address),
            scene_sandbox::kDropUpdateOffsetScanBytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_module_text_range(HMODULE module, std::uintptr_t& out_start,
                           std::size_t& out_size) noexcept {
    out_start = 0;
    out_size = 0;
    if (!module)
        return false;
    __try {
        const auto* base = reinterpret_cast<const unsigned char*>(module);
        IMAGE_DOS_HEADER dos{};
        std::memcpy(&dos, base, sizeof(dos));
        if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew >= 4096)
            return false;
        IMAGE_NT_HEADERS64 nt{};
        std::memcpy(&nt, base + dos.e_lfanew, sizeof(nt));
        if (nt.Signature != IMAGE_NT_SIGNATURE ||
            nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > 128)
            return false;
        const auto* sec = reinterpret_cast<const IMAGE_SECTION_HEADER*>(
            base + dos.e_lfanew + 4u + sizeof(IMAGE_FILE_HEADER) +
            nt.FileHeader.SizeOfOptionalHeader);
        for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i, ++sec) {
            char name[9]{};
            std::memcpy(name, sec->Name, 8);
            if (std::strcmp(name, ".text") != 0)
                continue;
            const std::size_t vsize = static_cast<std::size_t>(sec->Misc.VirtualSize);
            const std::size_t rsize = static_cast<std::size_t>(sec->SizeOfRawData);
            const std::size_t sz = (vsize && rsize) ? std::min(vsize, rsize)
                                                    : (vsize ? vsize : rsize);
            if (!sz || sz > nt.OptionalHeader.SizeOfImage ||
                std::size_t(sec->VirtualAddress) + sz > nt.OptionalHeader.SizeOfImage)
                return false;
            out_start = reinterpret_cast<std::uintptr_t>(base) + sec->VirtualAddress;
            out_size = sz;
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_start = 0;
        out_size = 0;
        return false;
    }
}

bool seh_find_unique_exact(std::uintptr_t start, std::size_t size, const unsigned char* pat,
                           std::size_t pat_len, std::uintptr_t& out_va) noexcept {
    out_va = 0;
    if (!start || !pat || !pat_len || size < pat_len)
        return false;
    __try {
        const auto* data = reinterpret_cast<const unsigned char*>(start);
        std::uintptr_t found = 0;
        std::size_t count = 0;
        const std::size_t last = size - pat_len;
        const unsigned char first = pat[0];
        for (std::size_t i = 0; i <= last; ++i) {
            if (data[i] != first)
                continue;
            if (std::memcmp(data + i, pat, pat_len) != 0)
                continue;
            found = start + i;
            if (++count > 1)
                return false;
        }
        if (count == 1) {
            out_va = found;
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_va = 0;
        return false;
    }
}

void resolve_client_normalizers_runtime(HMODULE client) noexcept {
    std::uintptr_t text_start = 0;
    std::size_t text_size = 0;
    if (!seh_module_text_range(client, text_start, text_size))
        return;

    static constexpr unsigned char kLightNormalizeSig[] = {
        0x48, 0x8b, 0xc4, 0x55, 0x56, 0x57, 0x48, 0x8d, 0x6c, 0x24, 0x90, 0x48, 0x81, 0xec, 0x70,
        0x01, 0x00, 0x00, 0xf3, 0x0f, 0x10, 0x41, 0x24, 0x48, 0x8b, 0xf9, 0x0f, 0x29, 0x70, 0xc8,
        0x0f, 0x57, 0xf6};
    static constexpr unsigned char kDropUpdateSig[] = {
        0x48, 0x8b, 0xc4, 0x53, 0x55, 0x56, 0x57, 0x41, 0x57, 0x48, 0x81, 0xec, 0xa0, 0x00, 0x00,
        0x00, 0xf6, 0x82, 0x90, 0x00, 0x00, 0x00, 0x02, 0x45, 0x0f, 0xb6, 0xf8, 0x44, 0x0f, 0x29,
        0x48, 0x98};
    static constexpr unsigned char kDropDestroySig[] = {
        0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x01, 0x48, 0x8b, 0xd9, 0x48, 0x85, 0xc0,
        0x74, 0x62, 0x83, 0xb8, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x75, 0x3f, 0x48, 0x8b, 0x90, 0xf0,
        0x00, 0x00, 0x00, 0x48, 0x85, 0xd2};

    std::uintptr_t norm_va = 0;
    if (seh_find_unique_exact(text_start, text_size, kLightNormalizeSig, sizeof(kLightNormalizeSig),
                              norm_va) &&
        plausible_code(norm_va)) {
        gNormalize = reinterpret_cast<NormalizeFn>(norm_va);
    }

    std::uintptr_t du_va = 0, dd_va = 0;
    if (seh_find_unique_exact(text_start, text_size, kDropUpdateSig, sizeof(kDropUpdateSig),
                              du_va) &&
        seh_find_unique_exact(text_start, text_size, kDropDestroySig, sizeof(kDropDestroySig),
                              dd_va) &&
        bytes_match(du_va, kDropUpdatePrologue, sizeof(kDropUpdatePrologue)) &&
        bytes_match(dd_va, kDropDestroyPrologue, sizeof(kDropDestroyPrologue)) &&
        drop_update_offsets_match(du_va)) {
        gDropUpdate = reinterpret_cast<DropUpdateFn>(du_va);
        gDropDestroy = reinterpret_cast<DropDestroyFn>(dd_va);
    }
}

void* scene_interface(const char* name, HMODULE module) noexcept {
    const auto create = reinterpret_cast<CreateInterfaceFn>(
        GetProcAddress(module, "CreateInterface"));
    if (!create)
        return nullptr;
    __try {
        return create(name, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void delete_object(void* object) noexcept {
    if (!object || !gDeleteObject)
        return;
    __try {
        gDeleteObject(gScene, object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void destroy_drop_shadow(Owned& owned) noexcept {
    if (!owned.drop_shadow)
        return;
    __try {
        if (gDropDestroy)
            gDropDestroy(&owned.drop_shadow);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    owned.drop_shadow = nullptr;
}

bool read_bounds(void* object, rig::Bounds& out) noexcept;

float drop_shadow_ground(void* object, const rig::Bounds* bounds) noexcept {
    if (!bounds || !bounds->valid())
        return scene_sandbox::kDropShadowEngineGround;
    float origin_z = 0.0f;
    __try {
        origin_z = reinterpret_cast<const float*>(static_cast<unsigned char*>(object) +
                                                  kObjectPropMatrix)[11];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return scene_sandbox::kDropShadowEngineGround;
    }
    return scene_sandbox::drop_shadow_ground(origin_z, bounds->mins[2]);
}

void call_drop_update(Owned& owned, bool character, float ground, const rig::Bounds* posed,
                      bool reshaped) noexcept {
    const float* posed_mins = (posed && posed->valid()) ? posed->mins : nullptr;
    const float* posed_maxs = (posed && posed->valid()) ? posed->maxs : nullptr;
    auto decal_sane = [posed_mins, posed_maxs](const unsigned char* decal, float mins[3],
                                               float maxs[3]) noexcept {
        std::memcpy(mins, decal + kDecalBox1Mins, sizeof(float) * 3);
        std::memcpy(maxs, decal + kDecalBox1Maxs, sizeof(float) * 3);
        return scene_sandbox::drop_shadow_decal_sane(mins, maxs, decal[kDecalDirty], posed_mins,
                                                     posed_maxs);
    };
    __try {
        auto* decal = static_cast<unsigned char*>(owned.drop_shadow);
        if (decal && reshaped && *reinterpret_cast<void**>(decal + kDecalOwner) == owned.object) {
            float pre_mins[3]{}, pre_maxs[3]{};
            if (decal_sane(decal, pre_mins, pre_maxs))
                *reinterpret_cast<std::uint32_t*>(decal + kDecalTransformHash) ^= 1u;
        }
        gDropUpdate(&owned.drop_shadow, owned.object, character, ground,
                    scene_sandbox::kDropShadowNoLimit);
        decal = static_cast<unsigned char*>(owned.drop_shadow);
        if (decal && *reinterpret_cast<void**>(decal + kDecalOwner) == owned.object) {
            float mins[3]{}, maxs[3]{};
            if (!decal_sane(decal, mins, maxs))
                return;
            bool expanded = false;
            if (character && posed_mins && posed_maxs) {
                if (scene_sandbox::expand_drop_shadow_box(mins, maxs, posed_mins, posed_maxs)) {
                    std::memcpy(decal + kDecalBox1Mins, mins, sizeof(mins));
                    std::memcpy(decal + kDecalBox1Maxs, maxs, sizeof(maxs));
                    if (gSetBounds)
                        gSetBounds(gScene, decal, mins, maxs);
                    expanded = true;
                }
            }
            if (reshaped || expanded)
                decal[kDecalDirty] = 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Create, refit or delete the drop-shadow decal for one spawned row. The
// client helper re-fits the box whenever the owner's +0x30 matrix changed
// (move, rotate, scale, gizmo drag); `reshaped` forces it for a pose edit.
void sync_drop_shadow(Owned& owned, const Item& item, bool reshaped = false) noexcept {
    const auto action = scene_sandbox::drop_shadow_action(
        gDropUpdate && gDropDestroy, owned.object && !item.is_light && !owned.barn_count,
        item.visible(), item.cast_shadows(), owned.drop_shadow != nullptr);
    if (action == scene_sandbox::DropShadowAction::Destroy) {
        destroy_drop_shadow(owned);
        return;
    }
    if (action != scene_sandbox::DropShadowAction::Update)
        return;
    rig::Bounds bounds{};
    const rig::Bounds* posed = read_bounds(owned.object, bounds) && bounds.valid() ? &bounds : nullptr;
    call_drop_update(owned, owned.rig != nullptr, drop_shadow_ground(owned.object, posed), posed,
                     reshaped);
}

void count_drop_shadows() noexcept {
    std::uint32_t count = 0;
    for (std::size_t index = 0; index < gLiveCount; ++index)
        if (gLive[index].drop_shadow)
            ++count;
    gDropShadows.store(count, std::memory_order_relaxed);
}

void delete_engine_objects(Owned& owned) noexcept {
    destroy_drop_shadow(owned);
    if (owned.barn_count) {
        for (std::uint32_t face = 0; face < owned.barn_count; ++face)
            delete_object(owned.barn[face]);
    } else {
        delete_object(owned.object);
    }
    owned.barn = {};
    owned.barn_count = 0;
    owned.object = nullptr;
}

void reset_anim_transport() noexcept;

void destroy_drag_preview(bool objects_invalid) noexcept {
    if (gDragPreview.object && !objects_invalid)
        delete_object(gDragPreview.object);
    gDragPreview = DragPreviewLive{};
    gPreviewShown.store(0, std::memory_order_relaxed);
    gPreviewPosed.store(0, std::memory_order_relaxed);
}

// CSceneWorld vtable slot 1 (0x14CC00) detour: drop every Dolly handle that
// belongs to the dying world before the engine frees it.
thread_local bool gOwnsSandboxLock = false;

void __fastcall destroy_hook(void* world) {
    if (world)
        dolly::map_edit_runtime::on_world_destroyed(world);
    if (gReady.load(std::memory_order_acquire) && world &&
        world == gWorld.load(std::memory_order_acquire)) {
        bool locked = false;
        if (!gOwnsSandboxLock) {
            for (int spin = 0; spin < 200; ++spin) {
                if (!gLock.test_and_set(std::memory_order_acquire)) {
                    locked = true;
                    break;
                }
                if (spin < 16)
                    SwitchToThread();
                else
                    Sleep(1);
            }
        }
        if (locked) {
            gOwnsSandboxLock = true;
            const auto generation = gWorldGeneration.load(std::memory_order_relaxed);
            destroy_drag_preview(gDragPreview.world != world);
            for (std::size_t index = 0; index < gLiveCount; ++index) {
                delete_engine_objects(gLive[index]);
                gLive[index] = Owned{};
            }
            gLiveCount = 0;
            clear_rig_infos();
            clear_drag_override();
            clear_bone_drag_override();
            clear_ik_drag_override();
            clear_face_drag_override();
            clear_clip_preview();
            clear_drag_preview();
            reset_anim_transport();
            {
                std::lock_guard<std::mutex> lock(gClipMutex);
                gClipStatus.fill(ClipStatus{});
            }
            gFreezeUid.store(0, std::memory_order_release);
            gClothResetUid.store(0, std::memory_order_release);
            gRiggedCount.store(0, std::memory_order_relaxed);
            gAttachedProps.store(0, std::memory_order_relaxed);
            gDropShadows.store(0, std::memory_order_relaxed);
            gSpawnedProps.store(0, std::memory_order_relaxed);
            gSpawnedLights.store(0, std::memory_order_relaxed);
            gPendingItems.store(0, std::memory_order_relaxed);
            gWorld.store(nullptr, std::memory_order_release);
            gWorldReady.store(0, std::memory_order_relaxed);
            gWorldGeneration.store(generation + 1, std::memory_order_release);
            gHandlesGeneration = generation + 1;
            gOwnsSandboxLock = false;
            gLock.clear(std::memory_order_release);
        } else {
            gKilledWorld.store(world, std::memory_order_release);
        }
    }
    if (gOriginalDestroy)
        gOriginalDestroy(world);
}

bool world_in_vector(std::uintptr_t count_addr, std::uintptr_t array_addr, void* world) noexcept {
    const auto count = *reinterpret_cast<std::uint32_t*>(count_addr);
    const auto array = *reinterpret_cast<std::uintptr_t*>(array_addr);
    if (count == 0 || count > kMaxRegistryWorlds || !array)
        return false;
    for (std::uint32_t index = 0; index < count; ++index)
        if (*reinterpret_cast<void**>(array + std::uintptr_t(index) * sizeof(void*)) == world)
            return true;
    return false;
}

bool world_alive(void* world) noexcept {
    if (!world || !gSceneBase || !gScene)
        return false;
    // Poll the global live CSceneWorld vector (0x9552F8/0x955300, maintained by
    // CSceneWorld ctor/dtor) or the registered-world vector ([scene+0x1128/0x1130])
    // before dereferencing: a freed world must never be read.
    __try {
        const auto scene = reinterpret_cast<std::uintptr_t>(gScene);
        const bool listed =
            world_in_vector(gSceneBase + gSceneLayout->all_worlds_count,
                            gSceneBase + gSceneLayout->all_worlds_array,
                            world) ||
            world_in_vector(scene + 0x1128, scene + 0x1130, world);
        if (!listed)
            return false;
        return *reinterpret_cast<void**>(world) ==
               reinterpret_cast<void*>(gSceneBase + kSceneWorldVtable);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void probe_world_diag(void* observed, std::uint32_t& reg_count, std::uintptr_t& obs_vt) noexcept {
    reg_count = 0;
    obs_vt = 0;
    __try {
        if (gSceneBase)
            reg_count = *reinterpret_cast<std::uint32_t*>(gSceneBase + gSceneLayout->all_worlds_count);
        if (observed)
            obs_vt = *reinterpret_cast<std::uintptr_t*>(observed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void write_owner(void* object, const Item& item) noexcept {
    if (!object)
        return;
    const auto handle = scene_sandbox::owner_handle(
        item, gPlayerHandle.load(std::memory_order_relaxed));
    __try {
        auto* slot = reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(object) +
                                                      kObjectOwner);
        *slot = handle;
        gLastOwnerHandle.store(*slot, std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void apply_visibility(void* object, const Item& item) noexcept {
    if (!object)
        return;
    const bool visible = item.visible();
    const bool is_light = item.is_light;
    const bool cast_shadows = item.cast_shadows();
    __try {
        auto* bytes = static_cast<unsigned char*>(object);
        if (visible)
            bytes[kObjectRenderByte] &= std::uint8_t(0xFFu ^ kObjectRenderHiddenBit);
        else
            bytes[kObjectRenderByte] |= std::uint8_t(kObjectRenderHiddenBit);
        if (is_light) {
            // +0x74 stays the dynamic shadow channel (0xFF): any other value is a
            // baked channel that still allocates a shadow map. Hidden lights stop
            // contributing through +0x78..+0x7A and release their shadow (+0x3D).
            const bool shadows = visible && cast_shadows;
            bytes[kObjectLightDesc + scene_sandbox::kLightDescShadowChannel] =
                scene_sandbox::kLightShadowChannelDynamic;
            bytes[kObjectLightDesc + kLightDescCastShadows] = shadows ? 1 : 0;
            bytes[kObjectLightCastShadows] = shadows ? 1 : 0;
            bytes[kObjectLightDesc + 0x78] = visible ? 1 : 0;
            bytes[kObjectLightDesc + 0x79] = visible ? 1 : 0;
            bytes[kObjectLightDesc + 0x7A] = visible ? 1 : 0;
            return;
        }
        auto* object_flags = reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags);
        *object_flags = scene_sandbox::apply_object_visible_flag(*object_flags, visible);
        // Bit 38 of the type flags is the shadow-caster bit the client's
        // EF_NOSHADOW sync toggles; SyncSceneObjectFlags (slot 141) publishes it.
        auto* type_flags = reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags);
        *type_flags = scene_sandbox::apply_prop_shadow_flag(*type_flags, cast_shadows);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void sync_flags(void* object, const Item& item) noexcept {
    if (!object)
        return;
    write_owner(object, item);
    apply_visibility(object, item);
    __try {
        if (gSyncFlags)
            gSyncFlags(gScene, object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void normalize_desc(unsigned char* desc) noexcept {
    if (gNormalize)
        gNormalize(desc, 0.001f);
    else
        scene_sandbox::normalize_light_desc(desc);
}

Owned* find_owned(std::uint32_t uid, std::size_t* index = nullptr) noexcept {
    for (std::size_t position = 0; position < gLiveCount; ++position)
        if (gLive[position].state.uid == uid) {
            if (index)
                *index = position;
            return &gLive[position];
        }
    return nullptr;
}

void publish_stage_crypto_tags() noexcept {
    player_capture::StageObjectTag tags[64]{};
    std::size_t count = 0;
    for (std::size_t i = 0; i < gLiveCount && count < 64u; ++i) {
        const auto& owned = gLive[i];
        if (!owned.object || owned.state.is_light)
            continue;
        auto& tag = tags[count++];
        tag.scene_object = reinterpret_cast<std::uintptr_t>(owned.object);
        tag.uid = owned.state.uid;
        tag.is_character = owned.rig != nullptr;
        tag.is_prop = !tag.is_character;
        const char* src = owned.state.model;
        if (src && *src) {
            const char* slash = std::strrchr(src, '/');
            const char* bslash = std::strrchr(src, '\\');
            if (bslash && (!slash || bslash > slash))
                slash = bslash;
            const char* base = slash ? slash + 1 : src;
            std::size_t len = 0;
            while (base[len] && base[len] != '.' && len < sizeof(tag.name) - 1u) {
                tag.name[len] = base[len];
                ++len;
            }
            tag.name[len] = '\0';
        }
    }
    player_capture::publish_stage_object_map(tags, count);
}

void remove_owned(std::size_t index) noexcept {
    if (index >= gLiveCount)
        return;
    if (gLive[index].rig)
        erase_rig_info(gLive[index].state.uid);
    for (std::size_t position = index; position + 1 < gLiveCount; ++position)
        gLive[position] = gLive[position + 1];
    gLive[--gLiveCount] = Owned{};
    publish_stage_crypto_tags();
}

void add_owned(void* object, const Item& item, LiveState state,
               const std::shared_ptr<RigState>* rig_state = nullptr) noexcept {
    if (find_owned(item.uid) || gLiveCount >= gLive.size())
        return;
    Owned owned{};
    owned.object = object;
    if (rig_state)
        owned.rig = *rig_state;
    owned.state.uid = item.uid;
    owned.state.flags = item.flags;
    owned.state.light_type = item.light_type;
    for (int index = 0; index < 3; ++index) {
        owned.state.position[index] = item.position[index];
        owned.state.angles[index] = item.angles[index];
        owned.state.color[index] = item.color[index];
    }
    owned.state.scale = item.scale;
    owned.state.intensity = item.intensity;
    owned.state.radius = item.radius;
    owned.state.inner_cone = item.inner_cone;
    owned.state.outer_cone = item.outer_cone;
    owned.state.softness = item.softness;
    owned.state.soft_y = item.soft_y;
    owned.state.luminaire_scale = item.luminaire_scale;
    std::memcpy(owned.state.model, item.model, sizeof(owned.state.model));
    owned.state.is_light = item.is_light;
    owned.state.state = state;
    gLive[gLiveCount++] = owned;
    publish_stage_crypto_tags();
}

void drop_all(bool objects_invalid) noexcept {
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        if (!objects_invalid)
            delete_engine_objects(gLive[index]);
        gLive[index] = Owned{};
    }
    gLiveCount = 0;
    publish_stage_crypto_tags();
    clear_rig_infos();
    {
        std::lock_guard<std::mutex> lock(gClipMutex);
        gClipStatus.fill(ClipStatus{});
    }
    gRiggedCount.store(0, std::memory_order_relaxed);
    gAttachedProps.store(0, std::memory_order_relaxed);
    gDropShadows.store(0, std::memory_order_relaxed);
    gSpawnedProps.store(0, std::memory_order_relaxed);
    gSpawnedLights.store(0, std::memory_order_relaxed);
    gPendingItems.store(0, std::memory_order_relaxed);
}

std::uint64_t hash_path(const char* path) noexcept {
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char* text = reinterpret_cast<const unsigned char*>(path); *text;
         ++text) {
        hash ^= *text;
        hash *= 1099511628211ull;
    }
    return hash ? hash : 1ull;
}

LoadSlot* find_slot(const char* path) noexcept {
    const auto hash = hash_path(path);
    const std::size_t length = std::strlen(path);
    for (auto& slot : gSlots) {
        if (slot.hash.load(std::memory_order_acquire) != hash ||
            slot.length.load(std::memory_order_acquire) != length)
            continue;
        if (std::memcmp(slot.path, path, length) == 0) {
            slot.last_used_tick.store(gTicks.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
            return &slot;
        }
    }
    return nullptr;
}

bool slot_in_use(const LoadSlot& slot) noexcept {
    const std::size_t length = slot.length.load(std::memory_order_acquire);
    if (!length || length >= sizeof(slot.path))
        return false;
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        if (!gLive[index].state.is_light && std::strcmp(gLive[index].state.model, slot.path) == 0)
            return true;
    }
    if (gDragPreview.object && std::strcmp(gDragPreview.model, slot.path) == 0)
        return true;
    if (const auto desired = std::atomic_load(&gDesired)) {
        const std::size_t count =
            std::min<std::size_t>(desired->count, scene_sandbox::kMaxItems);
        for (std::size_t index = 0; index < count; ++index) {
            if (!desired->items[index].is_light &&
                std::strcmp(desired->items[index].model, slot.path) == 0)
                return true;
        }
    }
    return false;
}

void release_manifest(void*& manifest) noexcept;

LoadSlot* evict_lru_slot() noexcept {
    LoadSlot* victim = nullptr;
    std::uint32_t oldest = ~0u;
    for (auto& slot : gSlots) {
        const auto st = LoadState(slot.state.load(std::memory_order_acquire));
        if (st != LoadState::Ready && st != LoadState::Failed)
            continue;
        if (slot_in_use(slot))
            continue;
        const std::uint32_t used = slot.last_used_tick.load(std::memory_order_relaxed);
        if (!victim || used < oldest) {
            victim = &slot;
            oldest = used;
        }
    }
    if (!victim)
        return nullptr;
    release_manifest(victim->manifest);
    void* handle = victim->handle.exchange(nullptr, std::memory_order_acq_rel);
    if (handle)
        InterlockedDecrement(reinterpret_cast<volatile LONG*>(
            static_cast<unsigned char*>(handle) + kResourceRefcount));
    victim->state.store(std::uint32_t(LoadState::Empty), std::memory_order_release);
    victim->hash.store(0, std::memory_order_release);
    victim->length.store(0, std::memory_order_release);
    victim->last_used_tick.store(0, std::memory_order_relaxed);
    victim->start_tick = 0;
    victim->start_ms = 0;
    victim->manifest_done_ms = 0;
    victim->failed_ms = 0;
    victim->retries = 0;
    victim->error_fallback = false;
    std::memset(victim->path, 0, sizeof(victim->path));
    return victim;
}

bool init_resource_name(unsigned char* name, const char* path) noexcept {
    std::memset(name, 0, kResourceNameBytes);
    // Inline 200-byte CBufferString header (RE_REPORT.md §5.2, client+0xA8B7F5)
    // avoids a heap allocation inside CResourceName::Init.
    const std::uint32_t inline_capacity = 0xC00000C8u;
    std::memcpy(name + 4, &inline_capacity, sizeof(inline_capacity));
    bool ok = false;
    __try {
        ok = gNameInit && gNameInit(name, path);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

bool is_error_model_data(void* data) noexcept {
    if (!data || !gStatusName || !gGetHandle)
        return false;
    static constexpr const char* kErrorModels[] = {
        "models/dev/error.vmdl",
        "models/error.vmdl",
    };
    for (const char* path : kErrorModels) {
        alignas(16) unsigned char err_name[kResourceNameBytes]{};
        if (!init_resource_name(err_name, path))
            continue;
        __try {
            if (gStatusName(gResource, err_name) != kResourceStatusResident)
                continue;
            void* err_handle = gGetHandle(gResource, err_name, true);
            if (err_handle && *reinterpret_cast<void**>(err_handle) == data)
                return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return false;
}

void* try_acquire_resident_handle(const unsigned char* name, bool& fallback) noexcept {
    fallback = false;
    void* handle = nullptr;
    __try {
        if (gStatusName && gGetHandle &&
            gStatusName(gResource, name) == kResourceStatusResident) {
            handle = gGetHandle(gResource, name, true);
            void* data = handle ? *reinterpret_cast<void**>(handle) : nullptr;
            if (handle && data != nullptr &&
                *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(handle) +
                                                 kResourceRefcount) > 0) {
                if (is_error_model_data(data)) {
                    fallback = true;
                    handle = nullptr;
                } else {
                    InterlockedIncrement(reinterpret_cast<volatile LONG*>(
                        static_cast<unsigned char*>(handle) + kResourceRefcount));
                }
            } else {
                handle = nullptr;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        handle = nullptr;
    }
    return handle;
}

void release_manifest(void*& manifest) noexcept {
    if (!manifest)
        return;
    void* target = manifest;
    manifest = nullptr;
    if (!gDestroyManifest || !gResource)
        return;
    __try {
        gDestroyManifest(gResource, target);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool manifest_done(void* manifest) noexcept {
    if (!manifest)
        return false;
    __try {
        return *(static_cast<const std::uint8_t*>(manifest) + 0x44) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

constexpr std::uint64_t kModelLoadTimeoutMs = 15000;
constexpr std::uint64_t kManifestGraceMs = 2500;
constexpr std::uint64_t kFailedRetryCooldownMs = 3000;
constexpr std::uint8_t kMaxModelRetries = 2;

void* enqueue_model_manifest(const char* path, bool immediate) noexcept {
    if (!gRequestGroup || !gResource || !path || !path[0])
        return nullptr;
    const char* name_ptr = path;
    ResourceManifestLoadDesc desc{};
    desc.count = 1;
    desc.names = &name_ptr;
    desc.blocking = 0;
    desc.immediate = immediate ? 1 : 0;
    desc.context = "dolly_sandbox";
    desc.priority = 0xFFu;
    void* manifest = nullptr;
    __try {
        manifest = gRequestGroup(gResource, &desc);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        manifest = nullptr;
    }
    return manifest;
}

std::int32_t query_resource_status(const unsigned char* name) noexcept {
    if (!gStatusName || !gResource)
        return -1;
    __try {
        return gStatusName(gResource, name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void request_model(const char* path) noexcept {
    if (!path || !path[0])
        return;
    const std::uint64_t now_ms = GetTickCount64();
    LoadSlot* target = find_slot(path);
    if (target) {
        const auto existing_state = LoadState(target->state.load(std::memory_order_acquire));
        if (existing_state != LoadState::Failed || target->error_fallback ||
            now_ms - target->failed_ms < kFailedRetryCooldownMs) {
            return;
        }
        release_manifest(target->manifest);
        target->state.store(std::uint32_t(LoadState::Empty), std::memory_order_release);
    } else {
        for (auto& candidate : gSlots) {
            if (!candidate.hash.load(std::memory_order_relaxed)) {
                target = &candidate;
                break;
            }
        }
        if (!target)
            target = evict_lru_slot();
        if (!target) {
            set_error(Error::ModelFailed, "The Scene sandbox model cache is full.");
            return;
        }
    }
    LoadSlot& slot = *target;
    std::memset(slot.path, 0, sizeof(slot.path));
    std::snprintf(slot.path, sizeof(slot.path), "%s", path);
    slot.length.store(std::uint32_t(std::strlen(slot.path)), std::memory_order_relaxed);
    slot.handle.store(nullptr, std::memory_order_relaxed);
    slot.manifest = nullptr;
    const std::uint32_t now_tick = gTicks.load(std::memory_order_relaxed);
    slot.start_tick = now_tick;
    slot.start_ms = now_ms;
    slot.manifest_done_ms = 0;
    slot.failed_ms = 0;
    slot.retries = 0;
    slot.error_fallback = false;
    slot.last_used_tick.store(now_tick, std::memory_order_relaxed);
    alignas(16) unsigned char name[kResourceNameBytes]{};
    if (!init_resource_name(name, slot.path)) {
        slot.failed_ms = now_ms;
        slot.error_fallback = true;
        slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
        slot.hash.store(hash_path(slot.path), std::memory_order_release);
        ++gLoadRevision;
        set_error(Error::ModelFailed, "The engine refused the model resource name.");
        return;
    }
    bool fallback = false;
    if (void* resident = try_acquire_resident_handle(name, fallback)) {
        slot.handle.store(resident, std::memory_order_release);
        slot.state.store(std::uint32_t(LoadState::Ready), std::memory_order_release);
        slot.hash.store(hash_path(slot.path), std::memory_order_release);
        ++gLoadRevision;
        return;
    }
    if (fallback) {
        slot.failed_ms = now_ms;
        slot.error_fallback = true;
        slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
        slot.hash.store(hash_path(slot.path), std::memory_order_release);
        ++gLoadRevision;
        set_error(Error::ModelFailed, "A stock model resolved to the engine error fallback; the row is skipped.");
        return;
    }
    void* manifest = enqueue_model_manifest(slot.path, false);
    if (!manifest) {
        slot.failed_ms = now_ms;
        slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
        slot.hash.store(hash_path(slot.path), std::memory_order_release);
        ++gLoadRevision;
        set_error(Error::ModelFailed, "ResourceSystem013 refused the async model manifest.");
        return;
    }
    slot.manifest = manifest;
    slot.state.store(std::uint32_t(LoadState::Pending), std::memory_order_release);
    slot.hash.store(hash_path(slot.path), std::memory_order_release);
}

void poll_pending_models() noexcept {
    const std::uint32_t now_tick = gTicks.load(std::memory_order_relaxed);
    const std::uint64_t now_ms = GetTickCount64();
    for (auto& slot : gSlots) {
        if (slot.state.load(std::memory_order_acquire) != std::uint32_t(LoadState::Pending))
            continue;
        alignas(16) unsigned char name[kResourceNameBytes]{};
        if (!init_resource_name(name, slot.path)) {
            release_manifest(slot.manifest);
            slot.failed_ms = now_ms;
            slot.error_fallback = true;
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            ++gLoadRevision;
            continue;
        }
        bool fallback = false;
        if (void* resident = try_acquire_resident_handle(name, fallback)) {
            release_manifest(slot.manifest);
            slot.handle.store(resident, std::memory_order_release);
            slot.state.store(std::uint32_t(LoadState::Ready), std::memory_order_release);
            ++gLoadRevision;
            continue;
        }
        if (fallback) {
            release_manifest(slot.manifest);
            slot.failed_ms = now_ms;
            slot.error_fallback = true;
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            ++gLoadRevision;
            set_error(Error::ModelFailed, "A stock model resolved to the engine error fallback; the row is skipped.");
            continue;
        }
        const std::uint32_t elapsed_ticks = now_tick - slot.start_tick;
        const std::uint64_t elapsed_ms = now_ms - slot.start_ms;
        const bool done = elapsed_ticks >= 3 && manifest_done(slot.manifest);
        if (done && slot.manifest_done_ms == 0)
            slot.manifest_done_ms = now_ms;
        const bool grace_expired =
            slot.manifest_done_ms != 0 && (now_ms - slot.manifest_done_ms) >= kManifestGraceMs;
        if (grace_expired || elapsed_ms >= kModelLoadTimeoutMs) {
            release_manifest(slot.manifest);
            if (slot.retries < kMaxModelRetries) {
                ++slot.retries;
                void* retry_manifest = enqueue_model_manifest(slot.path, true);
                if (retry_manifest) {
                    slot.manifest = retry_manifest;
                    slot.start_tick = now_tick;
                    slot.start_ms = now_ms;
                    slot.manifest_done_ms = 0;
                    continue;
                }
            }
            slot.failed_ms = now_ms;
            slot.state.store(std::uint32_t(LoadState::Failed), std::memory_order_release);
            ++gLoadRevision;
            char detail[200];
            std::snprintf(detail, sizeof(detail),
                          "Model could not become resident (status=%d, elapsed=%llums, done=%d, retries=%u).",
                          int(query_resource_status(name)),
                          static_cast<unsigned long long>(elapsed_ms), done ? 1 : 0,
                          unsigned(slot.retries));
            set_error(Error::ModelFailed, detail);
        }
    }
}

void release_models() noexcept {
    for (auto& slot : gSlots) {
        release_manifest(slot.manifest);
        void* handle = slot.handle.exchange(nullptr, std::memory_order_acq_rel);
        if (handle)
            InterlockedDecrement(reinterpret_cast<volatile LONG*>(
                static_cast<unsigned char*>(handle) + kResourceRefcount));
        slot.state.store(std::uint32_t(LoadState::Empty), std::memory_order_release);
        slot.hash.store(0, std::memory_order_release);
        slot.length.store(0, std::memory_order_relaxed);
        slot.start_tick = 0;
        slot.start_ms = 0;
        slot.manifest_done_ms = 0;
        slot.failed_ms = 0;
        slot.retries = 0;
        slot.error_fallback = false;
        std::memset(slot.path, 0, sizeof(slot.path));
    }
}

bool verify_modules(std::uintptr_t client_base) noexcept {
    HMODULE scene = GetModuleHandleW(L"scenesystem.dll");
    HMODULE resource = GetModuleHandleW(L"resourcesystem.dll");
    HMODULE mesh = GetModuleHandleW(L"meshsystem.dll");
    HMODULE client = GetModuleHandleW(L"client.dll");
    if (!scene || !resource || !mesh || !client) {
        set_error(Error::MissingModule, "Waiting for scenesystem, resourcesystem and meshsystem.");
        return false;
    }
    gSceneBase = reinterpret_cast<std::uintptr_t>(scene);
    dolly::map_edit_runtime::set_scene_module_base(0);
    gResourceBase = reinterpret_cast<std::uintptr_t>(resource);
    gMeshBase = reinterpret_cast<std::uintptr_t>(mesh);
    gClientBase = reinterpret_cast<std::uintptr_t>(client);
    if (client_base && client_base != gClientBase) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "client.dll moved after the bridge resolved it.");
        return false;
    }
    if (module_image_size(scene) != kSceneImageSize ||
        module_image_size(resource) != kResourceImageSize ||
        module_image_size(mesh) != kMeshImageSize) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch,
                  "The installed scene/resource/mesh modules are not reviewed build 6883/6889.");
        return false;
    }
    const SceneSystemLayout* matched_layout = nullptr;
    for (const auto& layout : kSceneLayouts) {
        if (*reinterpret_cast<void**>(gSceneBase + layout.singleton) !=
            reinterpret_cast<void*>(gSceneBase + layout.vtable)) {
            continue;
        }
        void* candidate_scene = reinterpret_cast<void*>(gSceneBase + layout.singleton);
        void** candidate_vt = *reinterpret_cast<void***>(candidate_scene);
        if (exact_slot(candidate_vt, kSlotDeleteObject, gSceneBase, layout.delete_object_slot) &&
            exact_slot(candidate_vt, kSlotSetBounds, gSceneBase, layout.set_bounds_slot) &&
            exact_slot(candidate_vt, kSlotCreateLight, gSceneBase, layout.create_light_slot) &&
            exact_slot(candidate_vt, kSlotSyncFlags, gSceneBase, layout.sync_flags_slot) &&
            exact_slot(candidate_vt, kSlotCreateObject, gSceneBase, layout.create_object_slot)) {
            matched_layout = &layout;
            gScene = candidate_scene;
            gSceneVtable = candidate_vt;
            break;
        }
    }
    if (!matched_layout) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The SceneSystem_002 singleton or vtable slots do not match a reviewed build.");
        return false;
    }
    gSceneLayout = matched_layout;
    dolly::map_edit_runtime::set_scene_module_base(gSceneBase);
    if (*reinterpret_cast<void**>(gResourceBase + kResourceSingleton) !=
        reinterpret_cast<void*>(gResourceBase + kResourceVtable)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The ResourceSystem013 singleton does not match 6883/6889.");
        return false;
    }
    void* resource_interface = scene_interface("ResourceSystem013", resource);
    if (resource_interface && resource_interface !=
                                  reinterpret_cast<void*>(gResourceBase + kResourceSingleton)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::InterfaceUnavailable,
                  "CreateInterface(ResourceSystem013) returned an unreviewed object.");
        return false;
    }
    gResource = reinterpret_cast<void*>(gResourceBase + kResourceSingleton);
    gResourceVtable = *reinterpret_cast<void***>(gResource);
    if (!exact_slot(gResourceVtable, kResourceSlotRequestGroup, gResourceBase,
                    kResourceRequestGroupSlot) ||
        !exact_slot(gResourceVtable, kResourceSlotDestroyManifest, gResourceBase,
                    kResourceDestroyManifestSlot) ||
        !exact_slot(gResourceVtable, kResourceSlotBlockingLoad, gResourceBase,
                    kResourceBlockingLoadSlot) ||
        !exact_slot(gResourceVtable, kResourceSlotStatusName, gResourceBase,
                    kResourceStatusNameSlot) ||
        !exact_slot(gResourceVtable, kResourceSlotHandle, gResourceBase,
                    kResourceHandleSlot)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The ResourceSystem013 vtable slots moved.");
        return false;
    }
    void* mesh_interface = scene_interface("MeshSystem001", mesh);
    if (!mesh_interface) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::InterfaceUnavailable, "CreateInterface(MeshSystem001) is unavailable.");
        return false;
    }
    gMesh = mesh_interface;
    gMeshVtable = *reinterpret_cast<void***>(gMesh);
    if (*reinterpret_cast<void**>(gMesh) != reinterpret_cast<void*>(gMeshBase + kMeshVtable) ||
        !exact_slot(gMeshVtable, kMeshSlotCreateSceneObject, gMeshBase,
                    kMeshCreateSceneObjectSlot)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "The MeshSystem001 vtable does not match 6883/6889.");
        return false;
    }
    if (!plausible_code(gSceneBase + gSceneLayout->light_bounds) ||
        !plausible_code(gMeshBase + kMeshBounds) ||
        !plausible_code(gSceneBase + gSceneLayout->world_destroy)) {
        gFatal.store(true, std::memory_order_release);
        set_error(Error::ModuleMismatch, "A reviewed scenesystem/meshsystem helper is missing.");
        return false;
    }
    gCreateLight = reinterpret_cast<CreateLightFn>(gSceneVtable[kSlotCreateLight]);
    gDeleteObject = reinterpret_cast<DeleteObjectFn>(gSceneVtable[kSlotDeleteObject]);
    gSyncFlags = reinterpret_cast<SyncFlagsFn>(gSceneVtable[kSlotSyncFlags]);
    gMeshBounds = reinterpret_cast<BoundsRefreshFn>(gMeshBase + kMeshBounds);
    gSetBounds = reinterpret_cast<SetBoundsFn>(gSceneVtable[kSlotSetBounds]);
    gLightBounds = reinterpret_cast<LightBoundsFn>(gSceneBase + gSceneLayout->light_bounds);
    gNameInit = reinterpret_cast<NameInitFn>(gResourceBase + kResourceNameInit);
    gRequestGroup = reinterpret_cast<RequestGroupFn>(gResourceVtable[kResourceSlotRequestGroup]);
    gDestroyManifest =
        reinterpret_cast<DestroyManifestFn>(gResourceVtable[kResourceSlotDestroyManifest]);
    gBlockingLoad = reinterpret_cast<BlockingLoadFn>(gResourceVtable[kResourceSlotBlockingLoad]);
    gStatusName = reinterpret_cast<StatusNameFn>(gResourceVtable[kResourceSlotStatusName]);
    gGetHandle = reinterpret_cast<GetHandleFn>(gResourceVtable[kResourceSlotHandle]);
    gCreateMesh = reinterpret_cast<CreateMeshFn>(gMeshVtable[kMeshSlotCreateSceneObject]);
    gBarnReady = false;
    gCreateBarn = nullptr;
    gAttributes = nullptr;
    gAttributeSync = nullptr;
    gObjectBounds = nullptr;
    if (exact_slot(gSceneVtable, kSlotCreateBarn, gSceneBase, gSceneLayout->create_barn_slot) &&
        exact_slot(gSceneVtable, kSlotAttributes, gSceneBase, gSceneLayout->attributes_slot) &&
        exact_slot(gSceneVtable, kSlotAttributeSync, gSceneBase, gSceneLayout->attribute_sync_slot) &&
        bytes_match(gSceneBase + gSceneLayout->object_bounds, kSceneObjectBoundsPrologue,
                    sizeof(kSceneObjectBoundsPrologue))) {
        gCreateBarn = reinterpret_cast<CreateBarnFn>(gSceneVtable[kSlotCreateBarn]);
        gAttributes = reinterpret_cast<AttributesFn>(gSceneVtable[kSlotAttributes]);
        gAttributeSync = reinterpret_cast<AttributeSyncFn>(gSceneVtable[kSlotAttributeSync]);
        gObjectBounds = reinterpret_cast<ObjectBoundsFn>(gSceneBase + gSceneLayout->object_bounds);
        gBarnReady = true;
    }
    gMeshMaskReady = false;
    gMeshMaskAttributes = nullptr;
    if (exact_slot(gSceneVtable, kSlotAttributes, gSceneBase, gSceneLayout->attributes_slot) &&
        bytes_match(gSceneBase + gSceneLayout->mesh_mask_getter, kMeshMaskGetterBytes,
                    sizeof(kMeshMaskGetterBytes)) &&
        bytes_match(gSceneBase + gSceneLayout->mesh_mask_setter,
                    gSceneLayout->mesh_mask_setter_bytes, gSceneLayout->mesh_mask_setter_size)) {
        gMeshMaskAttributes = reinterpret_cast<AttributesFn>(gSceneVtable[kSlotAttributes]);
        gMeshMaskReady = true;
    }
    bool mesh_hashed = false;
    for (const char* expected : kMeshSystemSha256s) {
        if (hash_matches(mesh, expected)) {
            mesh_hashed = true;
            break;
        }
    }
    gMorphReady =
        bytes_match(gMeshBase + kMeshFlexAlloc, kMeshFlexAllocBytes,
                    sizeof(kMeshFlexAllocBytes)) &&
        bytes_match(gMeshBase + kMeshFlexCount, kMeshFlexCountBytes,
                    sizeof(kMeshFlexCountBytes)) &&
        bytes_match(gSceneBase + gSceneLayout->flex_gate, gSceneLayout->flex_gate_bytes,
                    gSceneLayout->flex_gate_size) &&
        bytes_match(gSceneBase + gSceneLayout->flex_producer, kSceneFlexProducerBytes,
                    sizeof(kSceneFlexProducerBytes)) &&
        bytes_match(gSceneBase + gSceneLayout->flex_fetch1, kSceneFlexFetch1Bytes,
                    sizeof(kSceneFlexFetch1Bytes)) &&
        bytes_match(gSceneBase + gSceneLayout->morph_set_count, kSceneMorphSetCountBytes,
                    sizeof(kSceneMorphSetCountBytes)) &&
        mesh_hashed;
    gNormalize = nullptr;
    gDropUpdate = nullptr;
    gDropDestroy = nullptr;
    const std::uint32_t client_size = module_image_size(client);
    bool client_matched = false;
    for (const auto& row : kClientNormalizers) {
        if (client_size != row.image_size || !hash_matches(client, row.hash))
            continue;
        client_matched = true;
        if (plausible_code(gClientBase + row.rva))
            gNormalize = reinterpret_cast<NormalizeFn>(gClientBase + row.rva);
        if (row.drop_update && row.drop_destroy &&
            bytes_match(gClientBase + row.drop_update, kDropUpdatePrologue,
                        sizeof(kDropUpdatePrologue)) &&
            bytes_match(gClientBase + row.drop_destroy, kDropDestroyPrologue,
                        sizeof(kDropDestroyPrologue)) &&
            drop_update_offsets_match(gClientBase + row.drop_update)) {
            gDropUpdate = reinterpret_cast<DropUpdateFn>(gClientBase + row.drop_update);
            gDropDestroy = reinterpret_cast<DropDestroyFn>(gClientBase + row.drop_destroy);
        }
        break;
    }
    if (!client_matched)
        resolve_client_normalizers_runtime(client);
    return true;
}

bool install_destroy_hook() noexcept {
    auto target = reinterpret_cast<void*>(gSceneBase + gSceneLayout->world_destroy);
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&destroy_hook),
                      reinterpret_cast<void**>(&gOriginalDestroy)) != MH_OK)
        return false;
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        gOriginalDestroy = nullptr;
        return false;
    }
    gDestroyHooked = true;
    return true;
}

void uninstall_destroy_hook() noexcept {
    if (!gDestroyHooked)
        return;
    MH_DisableHook(reinterpret_cast<void*>(gSceneBase + gSceneLayout->world_destroy));
    MH_RemoveHook(reinterpret_cast<void*>(gSceneBase + gSceneLayout->world_destroy));
    gDestroyHooked = false;
    gOriginalDestroy = nullptr;
}

struct SkeletonView {
    std::int32_t count = 0;
    const void* names = nullptr;
    const void* parents = nullptr;
    const void* positions = nullptr;
    const void* rotations = nullptr;
    const void* scales = nullptr;
};

std::int32_t skeleton_count(const unsigned char* skeleton, std::size_t offset) noexcept {
    return *reinterpret_cast<const std::int32_t*>(skeleton + offset);
}

const void* skeleton_data(const unsigned char* skeleton, std::size_t offset) noexcept {
    return *reinterpret_cast<const void* const*>(skeleton + offset + 8);
}

bool read_skeleton_view(const void* model, SkeletonView& view) noexcept {
    if (!model)
        return false;
    __try {
        const auto* skeleton = static_cast<const unsigned char*>(model) + kModelSkeleton;
        view.count = skeleton_count(skeleton, kSkeletonParents);
        if (view.count < 2 || view.count > std::int32_t(rig::kMaxBones) ||
            skeleton_count(skeleton, kSkeletonNames) != view.count ||
            skeleton_count(skeleton, kSkeletonPositions) != view.count ||
            skeleton_count(skeleton, kSkeletonRotations) != view.count ||
            skeleton_count(skeleton, kSkeletonScales) != view.count)
            return false;
        view.names = skeleton_data(skeleton, kSkeletonNames);
        view.parents = skeleton_data(skeleton, kSkeletonParents);
        view.positions = skeleton_data(skeleton, kSkeletonPositions);
        view.rotations = skeleton_data(skeleton, kSkeletonRotations);
        view.scales = skeleton_data(skeleton, kSkeletonScales);
        return view.names && view.parents && view.positions && view.rotations && view.scales;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool copy_skeleton(const SkeletonView& view, std::int16_t* parents, float* positions,
                   float* rotations, float* scales, char* names) noexcept {
    const std::size_t count = std::size_t(view.count);
    __try {
        std::memcpy(parents, view.parents, count * sizeof(std::int16_t));
        std::memcpy(positions, view.positions, count * 3 * sizeof(float));
        std::memcpy(rotations, view.rotations, count * 4 * sizeof(float));
        std::memcpy(scales, view.scales, count * sizeof(float));
        const auto* table = static_cast<const char* const*>(view.names);
        for (std::size_t bone = 0; bone < count; ++bone) {
            const char* text = table[bone];
            char* out = names + bone * kRigNameBytes;
            std::memset(out, 0, kRigNameBytes);
            if (!text)
                return false;
            for (std::size_t c = 0; c + 1 < kRigNameBytes && text[c]; ++c)
                out[c] = text[c];
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_flex_controller(const void* model, std::int32_t index, char* name, float& low,
                          float& high) noexcept {
    __try {
        const auto* bytes = static_cast<const unsigned char*>(model);
        const auto* table = *reinterpret_cast<const unsigned char* const* const*>(
            bytes + kModelFlexControllers);
        if (!table)
            return false;
        const unsigned char* entry = table[index];
        if (!entry)
            return false;
        const char* text = *reinterpret_cast<const char* const*>(entry + kFlexControllerName);
        if (!text)
            return false;
        std::size_t length = 0;
        for (; length < kFlexNameBytes; ++length) {
            const char c = text[length];
            if (!c)
                break;
            if (c < 0x20 || c > 0x7E)
                return false;
            name[length] = c;
        }
        if (length == 0 || length >= kFlexNameBytes)
            return false;
        name[length] = 0;
        std::memcpy(&low, entry + kFlexControllerMin, sizeof(float));
        std::memcpy(&high, entry + kFlexControllerMax, sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_flex_count(const void* model, std::int32_t& count) noexcept {
    __try {
        count = *reinterpret_cast<const std::int32_t*>(static_cast<const unsigned char*>(model) +
                                                       kModelFlexCount);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

rig::MorphRig load_morph_rig(const void* model) noexcept {
    if (!gMorphReady || !model)
        return {};
    try {
        std::int32_t count = 0;
        if (!read_flex_count(model, count) || count <= 0 ||
            count > std::int32_t(rig::kMaxMorphControllers))
            return {};
        std::vector<rig::FlexControllerDesc> descs(static_cast<std::size_t>(count));
        char name[kFlexNameBytes]{};
        for (std::int32_t i = 0; i < count; ++i) {
            float low = 0.0f, high = 0.0f;
            if (!read_flex_controller(model, i, name, low, high) || !std::isfinite(low) ||
                !std::isfinite(high) || low > high)
                return {};
            descs[std::size_t(i)] = {name, low, high};
        }
        return rig::build_morph_rig(descs);
    } catch (...) {
        return {};
    }
}

bool flex_values(void* object, std::size_t count, float*& data) noexcept {
    data = nullptr;
    __try {
        auto* bytes = static_cast<unsigned char*>(object);
        if (*reinterpret_cast<const std::uintptr_t*>(bytes) != gSceneBase + kSceneAnimatableVtable)
            return false;
        const auto n = *reinterpret_cast<const std::int32_t*>(bytes + kObjectFlexCount);
        data = *reinterpret_cast<float**>(bytes + kObjectFlexValues);
        return data && n > 0 && n == std::int32_t(count);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        data = nullptr;
        return false;
    }
}

bool write_flex_values(float* data, const float* values, std::size_t count) noexcept {
    __try {
        std::memcpy(data, values, count * sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void drop_morphs(RigState& state) noexcept {
    state.morph_rig = rig::MorphRig{};
    state.morph_weights.clear();
    state.morph_written = false;
    state.expressions.morph_jaw = false;
}

std::shared_ptr<RigState> load_rig(const void* model, const char* model_path = nullptr) noexcept {
    SkeletonView view{};
    if (!read_skeleton_view(model, view))
        return {};
    try {
        const std::size_t count = std::size_t(view.count);
        std::vector<std::int16_t> parents(count);
        std::vector<float> positions(count * 3), rotations(count * 4), scales(count);
        std::vector<char> names(count * kRigNameBytes);
        if (!copy_skeleton(view, parents.data(), positions.data(), rotations.data(),
                           scales.data(), names.data()))
            return {};
        auto state = std::make_shared<RigState>();
        auto& skeleton = state->skeleton;
        skeleton.names.reserve(count);
        skeleton.parents = std::move(parents);
        skeleton.bind_local.resize(count);
        for (std::size_t bone = 0; bone < count; ++bone) {
            skeleton.names.emplace_back(names.data() + bone * kRigNameBytes);
            auto& local = skeleton.bind_local[bone];
            for (int axis = 0; axis < 3; ++axis)
                local.position[axis] = positions[bone * 3 + axis];
            local.rotation = {rotations[bone * 4 + 0], rotations[bone * 4 + 1],
                              rotations[bone * 4 + 2], rotations[bone * 4 + 3]};
            local.scale = scales[bone];
        }
        if (!rig::valid_skeleton(skeleton))
            return {};
        state->classes = rig::classify(skeleton);
        state->map = rig::build_rig_map(skeleton, state->classes);
        if (!state->map.riggable())
            return {};
        const std::string_view path =
            model_path ? std::string_view(model_path, strnlen(model_path, scene_sandbox::kModelBytes))
                       : std::string_view();
        state->expressions = rig::build_expression_rig(skeleton, state->classes, state->map, path);
        state->morph_rig = load_morph_rig(model);
        state->expressions.morph_jaw = state->morph_rig.has_jaw();
        state->ik = rig::build_ik_rig(skeleton, state->map);
        state->matrices.resize(count);
        std::vector<rig::BoneTransform> bind_model;
        if (rig::solve_model(skeleton, {}, {}, bind_model) && bind_model.size() == count) {
            state->bind_model_rot.resize(count);
            for (std::size_t bone = 0; bone < count; ++bone)
                state->bind_model_rot[bone] = rig::quat_normalize(bind_model[bone].rotation);
            state->bind_model = std::move(bind_model);
        }
        return state;
    } catch (...) {
        return {};
    }
}

bool palette(void* object, std::size_t bones, unsigned char*& data) noexcept {
    data = nullptr;
    __try {
        auto* bytes = static_cast<unsigned char*>(object);
        if (*reinterpret_cast<const std::uintptr_t*>(bytes) != gSceneBase + kSceneAnimatableVtable)
            return false;
        const auto count = *reinterpret_cast<const std::int32_t*>(bytes + kObjectBoneCount);
        data = *reinterpret_cast<unsigned char**>(bytes + kObjectBones);
        return data && count == std::int32_t(bones);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        data = nullptr;
        return false;
    }
}

bool write_palette(unsigned char* data, const rig::Matrix3x4* matrices,
                   std::size_t bones) noexcept {
    __try {
        std::memcpy(data, matrices, bones * sizeof(rig::Matrix3x4));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void refresh_bounds(void* object) noexcept {
    __try {
        if (gMeshBounds)
            gMeshBounds(object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool read_bounds(void* object, rig::Bounds& out) noexcept {
    __try {
        const auto* block =
            *reinterpret_cast<const unsigned char* const*>(static_cast<unsigned char*>(object) +
                                                           kObjectBoundsBlock);
        if (!block)
            return false;
        std::memcpy(out.mins, block + kBoundsBlockMins, sizeof(out.mins));
        std::memcpy(out.maxs, block + kBoundsBlockMaxs, sizeof(out.maxs));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void push_bounds(void* object, const rig::Bounds& bounds) noexcept {
    __try {
        if (gSetBounds)
            gSetBounds(gScene, object, bounds.mins, bounds.maxs);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void refresh_posed_bounds(void* object, const RigState& state, const Item& item) noexcept {
    refresh_bounds(object);
    rig::Bounds mesh{};
    if (!read_bounds(object, mesh) || !mesh.valid())
        return;
    rig::Bounds posed{};
    if (!rig::posed_bounds(state.matrices.data(), state.matrices.size(),
                           rig::kPoseBoundsPadding, item.scale, &mesh, posed) ||
        rig::contains(mesh, posed))
        return;
    push_bounds(object, posed);
}

double wall_seconds() noexcept {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// The pose a character shows: its published DLYRIG01 pose, layered in order:
//   1. optional lossless DLYDNS01 dense stream sampled at gAnimTime
//   2. sparse DLYANM01 pose keys (+ cloth) interpolated at gAnimTime
//   3. optional DLYLAY01 animation layer stack evaluated BEFORE Limb IK & cloth
// The base preset, bodygroups and attachment stay the published ones.
const rig::Pose* shown_pose(std::uint32_t uid, rig::Pose& keyed,
                            const RigState* rig_state = nullptr) noexcept {
    const rig::Pose* published = gAppliedPose ? gAppliedPose->find(uid) : nullptr;
    const auto dense_bundle = editor_dense_anim_snapshot();
    const auto layer_stack = editor_anim_layers_snapshot();
    const dense_anim::DenseStream* dense = dense_bundle ? dense_bundle->find(uid) : nullptr;
    const bool has_sparse = gAnim && gAnim->has_poses(uid);
    const bool has_layers = layer_stack && layer_stack->has_layers(uid);
    if (!dense && !has_sparse && !has_layers)
        return published;
    try {
        keyed = published ? *published : rig::Pose{};
        bool modified = false;
        if (dense) {
            if (dense_anim::sample_pose(*dense, gAnimTime, keyed))
                modified = true;
        }
        if (has_sparse) {
            rig::Pose sampled;
            if (anim::evaluate_pose(*gAnim, uid, gAnimTime, sampled)) {
                keyed.controls = sampled.controls;
                keyed.details = sampled.details;
                keyed.ik = sampled.ik;
                if (dense) {
                    const bool has_root_pos = std::abs(sampled.root_pos[0]) > 1e-4f ||
                                              std::abs(sampled.root_pos[1]) > 1e-4f ||
                                              std::abs(sampled.root_pos[2]) > 1e-4f;
                    const bool has_root_rot = std::abs(sampled.root_rot[0]) > 1e-4f ||
                                              std::abs(sampled.root_rot[1]) > 1e-4f ||
                                              std::abs(sampled.root_rot[2]) > 1e-4f;
                    if (has_root_pos)
                        keyed.root_pos = sampled.root_pos;
                    if (has_root_rot)
                        keyed.root_rot = sampled.root_rot;
                    for (const auto& ov : sampled.bones)
                        keyed.set_bone(ov.key, ov.angles);
                } else {
                    keyed.bones = std::move(sampled.bones);
                    keyed.root_pos = sampled.root_pos;
                    keyed.root_rot = sampled.root_rot;
                }
                modified = true;
            }
            rig::ClothSettings cloth;
            if (anim::evaluate_cloth(*gAnim, uid, gAnimTime, cloth)) {
                keyed.cloth = cloth;
                modified = true;
            }
        }
        if (has_layers) {
            const rig::Skeleton* skel = rig_state ? &rig_state->skeleton : nullptr;
            const std::vector<rig::BoneClass>* cls = rig_state ? &rig_state->classes : nullptr;
            keyed = anim_layers::evaluate_stack(*layer_stack, uid, gAnimTime, keyed, skel, cls);
            modified = true;
        }
        return modified ? &keyed : published;
    } catch (...) {
        return published;
    }
}

struct ClipFrame {
    bool active = false;
    bool changed = true;
    const rig::Skeleton* base = nullptr;
    const std::vector<rig::Attachment>* attach = nullptr;
    ClipStatus status{};
    std::uint32_t id = 0;
    double time = 0.0;
    bool playing = false;
    bool drives_legs = true;
    bool from_timeline = false;
    double timeline_time = 0.0;
    std::uint32_t timeline_revision = 0;
    // Ground travel (model units, model X / Y) the shown frame puts under the
    // roots: root motion plus a chain's carried offset. RigInfo turns it into
    // the world offset the viewport marker follows.
    float travel[2]{};
};

void publish_clip_status(const ClipStatus& status) noexcept {
    if (!status.uid)
        return;
    std::lock_guard<std::mutex> lock(gClipMutex);
    ClipStatus* empty = nullptr;
    for (auto& slot : gClipStatus) {
        if (slot.uid == status.uid) {
            slot = status;
            return;
        }
        if (!slot.uid && !empty)
            empty = &slot;
    }
    if (empty)
        *empty = status;
}

void erase_clip_status(std::uint32_t uid) noexcept {
    std::lock_guard<std::mutex> lock(gClipMutex);
    for (auto& slot : gClipStatus)
        if (slot.uid == uid)
            slot = ClipStatus{};
}

bool chain_motion(void* context, const anim::Strip& strip, double clip_time,
                  anim::Planar& out) {
    const auto& state = *static_cast<const RigState*>(context);
    std::shared_ptr<const clip_service::Prepared> prepared;
    if (clip_service::prepared(state.shape, strip.clip_id, prepared) !=
            clip_service::State::Ready ||
        !prepared || !prepared->clip)
        return false;
    out = anim::planar_of(
        vnmclip::root_motion(*prepared->clip, clip_time, strip.loop, strip.in_place));
    return true;
}

bool evaluate_clip_stack(RigState& state, const anim::ClipLayer* layers,
                         const std::shared_ptr<const clip_service::Prepared>* prepared,
                         const bool* ready, std::size_t count, const rig::Skeleton& base,
                         rig::BoneTransform* out_pose, bool& settled) {
    const std::size_t bones = state.clip_pose.bind_local.size();
    if (!out_pose || !bones || base.bind_local.size() != bones)
        return false;
    auto sample_layer = [&](std::size_t i, double clip_time, rig::BoneTransform* dst) {
        const anim::Strip& strip = *layers[i].strip;
        if (!vnmclip::sample_clip(*prepared[i]->clip, prepared[i]->binding, base, clip_time,
                                  strip.loop, strip.in_place, dst, bones))
            return false;
        anim::Planar offset;
        if (!anim::chain_offset(*gAnim, layers[i].index, &chain_motion, &state, offset))
            settled = false;
        if (offset.x != 0.0f || offset.y != 0.0f || offset.yaw != 0.0f) {
            const rig::BoneTransform shift = anim::planar_transform(offset);
            for (std::size_t bone = 0; bone < bones && bone < base.size(); ++bone)
                if (bone >= base.parents.size() || base.parents[bone] < 0)
                    dst[bone] = rig::concat(shift, dst[bone]);
        }
        return true;
    };
    const rig::BoneClass* cls = state.classes.size() == bones ? state.classes.data() : nullptr;
    // B07: immutable bind skeleton reference (never conflated with state.idle).
    const rig::BoneTransform* bind_rest =
        state.skeleton.bind_local.size() == bones ? state.skeleton.bind_local.data() : nullptr;
    std::copy_n(base.bind_local.data(), bones, out_pose);
    state.fade_a.resize(bones);
    state.fade_b.resize(bones);
    std::vector<rig::BoneTransform> clip_first_rest;
    bool has_applied = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (!ready[i])
            continue;
        const anim::Strip& strip = *layers[i].strip;
        if (!sample_layer(i, layers[i].clip_time, state.fade_b.data()))
            return false;
        const bool masked_or_add =
            strip.mask != anim::StripMask::Full || strip.additive || strip.weight < 0.995f;
        const float eff_w = has_applied ? (strip.weight * layers[i].weight) : strip.weight;
        if (masked_or_add) {
            const rig::BoneTransform* rest_ptr = bind_rest;
            if (strip.additive) {
                if (strip.additive_ref == anim::AdditiveRef::Identity) {
                    rest_ptr = nullptr;
                } else if (strip.additive_ref == anim::AdditiveRef::ClipFirstFrame) {
                    clip_first_rest.resize(bones);
                    if (!vnmclip::sample_clip(*prepared[i]->clip, prepared[i]->binding,
                                              state.skeleton, double(strip.trim_in), strip.loop,
                                              strip.in_place, clip_first_rest.data(), bones))
                        return false;
                    rest_ptr = clip_first_rest.data();
                }
            }
            std::copy_n(out_pose, bones, state.fade_a.data());
            if (!anim::blend_frames_masked(state.fade_a.data(), state.fade_b.data(), rest_ptr, cls,
                                           bones, strip.mask, strip.additive, eff_w, out_pose))
                return false;
        } else if (!has_applied) {
            std::copy_n(state.fade_b.data(), bones, out_pose);
        } else {
            std::copy_n(out_pose, bones, state.fade_a.data());
            if (!anim::blend_frames(state.fade_a.data(), state.fade_b.data(), bones, eff_w,
                                    out_pose))
                return false;
        }
        has_applied = true;
    }
    return has_applied;
}

void timeline_clip(RigState& state, const Item& item, const rig::Pose* pose,
                   ClipFrame& frame) noexcept {
    anim::ClipLayer layers[anim::kMaxActiveClips];
    const std::size_t count =
        anim::clip_layers(*gAnim, item.uid, gAnimTime, layers, anim::kMaxActiveClips);
    if (!count)
        return;
    std::shared_ptr<const clip_service::Prepared> prepared[anim::kMaxActiveClips];
    bool ready[anim::kMaxActiveClips]{};
    std::size_t ready_count = 0;
    std::size_t dominant = 0;
    float dominant_weight = -1.0f;
    for (std::size_t i = 0; i < count; ++i) {
        switch (clip_service::prepared(state.shape, layers[i].strip->clip_id, prepared[i])) {
        case clip_service::State::Loading:
            frame.status.loading = true;
            break;
        case clip_service::State::Failed:
            frame.status.failed = true;
            break;
        case clip_service::State::Ready:
            ready[i] = prepared[i] && prepared[i]->clip;
            if (ready[i]) {
                ++ready_count;
                const float score = layers[i].weight * layers[i].strip->weight;
                if (score >= dominant_weight) {
                    dominant_weight = score;
                    dominant = i;
                }
            }
            break;
        }
    }
    if (!ready_count)
        return;
    const bool idle = pose && pose->preset == rig::Preset::Idle && state.has_idle();
    const rig::Skeleton& base = idle ? state.idle : state.skeleton;
    frame.changed = !(state.animating && state.anim_shown == gAnimTime &&
                      state.anim_shown_revision == gAppliedAnimRevision &&
                      state.anim_shown_idle == idle && state.shown_id == 0);
    if (frame.changed) {
        bool settled = (ready_count == count);
        bool sampled = false;
        try {
            sampled = evaluate_clip_stack(state, layers, prepared, ready, count, base,
                                          state.clip_pose.bind_local.data(), settled);
        } catch (...) {
            sampled = false;
        }
        if (!sampled) {
            frame.status.failed = true;
            return;
        }
        state.shown_id = 0;
        state.shown_time = -1.0;
        state.anim_shown = settled ? gAnimTime : -1.0;
        state.anim_shown_revision = gAppliedAnimRevision;
        state.anim_shown_idle = idle;
    }
    const auto& shown = *prepared[dominant];
    const anim::Strip& strip = *layers[dominant].strip;
    frame.status.loading = false;
    frame.status.failed = false;
    frame.status.clip_id = strip.clip_id;
    frame.status.time = float(vnmclip::clip_time(*shown.clip, layers[dominant].clip_time, strip.loop));
    frame.status.duration = shown.clip->duration;
    frame.status.frames = shown.clip->frame_count;
    frame.status.matched = std::uint32_t(shown.binding.matched);
    frame.status.retargeted = shown.retargeted;
    frame.status.has_root_motion = shown.clip->has_root_motion;
    {
        float travel_acc[2]{};
        float weight_sum = 0.0f;
        for (std::size_t i = 0; i < count; ++i) {
            if (!ready[i])
                continue;
            const anim::Strip& layer = *layers[i].strip;
            const float lw = layers[i].weight * layer.weight;
            if (lw <= 0.0f)
                continue;
            anim::Planar offset;
            anim::chain_offset(*gAnim, layers[i].index, &chain_motion, &state, offset);
            const anim::Planar moved = anim::compose(
                offset, anim::planar_of(vnmclip::root_motion(*prepared[i]->clip, layers[i].clip_time,
                                                             layer.loop, layer.in_place)));
            travel_acc[0] += moved.x * lw;
            travel_acc[1] += moved.y * lw;
            weight_sum += lw;
        }
        for (int axis = 0; axis < 2; ++axis) {
            const float v = weight_sum > 1e-6f ? (travel_acc[axis] / weight_sum) : 0.0f;
            frame.travel[axis] = std::isfinite(v) ? v : 0.0f;
        }
    }
    if (state.prepared != prepared[dominant])
        state.prepared = prepared[dominant];
    frame.active = true;
    frame.base = &state.clip_pose;
    frame.attach = &shown.attach;
    frame.id = strip.clip_id;
    frame.drives_legs = false;
    for (std::size_t i = 0; i < count; ++i)
        if (ready[i] && anim::strip_drives_legs(layers[i].strip->mask))
            frame.drives_legs = true;
    frame.time = layers[dominant].clip_time;
    frame.from_timeline = true;
    frame.timeline_time = gAnimTime;
    frame.timeline_revision = gAppliedAnimRevision;
}

void evaluate_clip(RigState& state, const Item& item, const rig::Pose* pose,
                   ClipFrame& frame) noexcept {
    frame = ClipFrame{};
    frame.status.uid = item.uid;
    const rig::ClipRef* committed = pose && pose->clip.active() ? &pose->clip : nullptr;
    if (committed) {
        if (!committed->same(state.applied)) {
            state.applied = *committed;
            state.anchor = gStageTime;
        }
    } else {
        state.applied = rig::ClipRef{};
    }
    if (!state.shape || state.clip_pose.size() != state.skeleton.size())
        return;
    std::uint32_t id = 0;
    bool preview = false, loop = true, in_place = true;
    double time = 0.0;
    if (gClipPreviewLive.active && gClipPreviewLive.uid == item.uid && gClipPreviewLive.id) {
        id = gClipPreviewLive.id;
        preview = true;
        in_place = gClipPreviewLive.in_place >= 0 ? gClipPreviewLive.in_place != 0
                   : committed                    ? committed->in_place
                                                  : true;
        if (gClipPreviewLive.time >= 0.0f) {
            time = gClipPreviewLive.time;
            loop = committed ? committed->loop : true;
        } else {
            time = std::max(0.0, wall_seconds() - gClipPreviewStart);
        }
    } else if (gAnim && gAnim->has_strips(item.uid)) {
        timeline_clip(state, item, pose, frame);
        frame.playing = frame.active && gAnimClockMoving;
        return;
    } else if (committed) {
        id = committed->id;
        loop = committed->loop;
        in_place = committed->in_place;
        time = committed->paused
                   ? double(committed->time)
                   : double(committed->time) + (gStageTime - state.anchor) * committed->speed;
    }
    if (!id)
        return;
    frame.status.clip_id = id;
    frame.status.preview = preview;
    std::shared_ptr<const clip_service::Prepared> prepared;
    switch (clip_service::prepared(state.shape, id, prepared)) {
    case clip_service::State::Loading:
        frame.status.loading = true;
        return;
    case clip_service::State::Failed:
        frame.status.failed = true;
        return;
    case clip_service::State::Ready:
        break;
    }
    if (!prepared || !prepared->clip) {
        frame.status.failed = true;
        return;
    }
    if (state.prepared != prepared)
        state.prepared = prepared;
    const auto& clip = *prepared->clip;
    const bool idle = pose && pose->preset == rig::Preset::Idle && state.has_idle();
    const rig::Skeleton& base = idle ? state.idle : state.skeleton;
    frame.status.time = float(vnmclip::clip_time(clip, time, loop));
    frame.status.duration = clip.duration;
    frame.status.frames = clip.frame_count;
    frame.status.matched = std::uint32_t(prepared->binding.matched);
    frame.status.retargeted = prepared->retargeted;
    frame.status.has_root_motion = clip.has_root_motion;
    {
        const anim::Planar moved = anim::planar_of(vnmclip::root_motion(clip, time, loop, in_place));
        frame.travel[0] = std::isfinite(moved.x) ? moved.x : 0.0f;
        frame.travel[1] = std::isfinite(moved.y) ? moved.y : 0.0f;
    }
    frame.changed = !(state.animating && state.shown_id == id && state.shown_time == time &&
                      state.shown_in_place == in_place && state.shown_loop == loop &&
                      state.shown_idle == idle);
    if (frame.changed) {
        if (!vnmclip::sample_clip(clip, prepared->binding, base, time, loop, in_place,
                                  state.clip_pose.bind_local.data(),
                                  state.clip_pose.bind_local.size())) {
            frame.status.failed = true;
            return;
        }
        state.shown_id = id;
        state.shown_time = time;
        state.shown_in_place = in_place;
        state.shown_loop = loop;
        state.shown_idle = idle;
    }
    frame.active = true;
    frame.base = &state.clip_pose;
    frame.attach = &prepared->attach;
    frame.id = id;
    frame.time = time;
    frame.playing = preview ? !(gClipPreviewLive.time >= 0.0f)
                            : committed && !committed->paused;
}

void build_cloth(RigState& state) noexcept {
    try {
        const std::vector<char>* constrained =
            state.constraints && state.constraints->fits(state.skeleton)
                ? &state.constraints->constrained
                : nullptr;
        rig::ConstrainedSolve rest;
        const bool has_rest =
            state.cloth_fe && state.has_idle() &&
            rig::solve_constrained(state.idle, {}, state.attach, state.constraints.get(), nullptr,
                                   rest);
        auto cloth = std::make_shared<rig::ClothRig>(rig::build_cloth_rig(
            state.skeleton, state.classes, constrained, state.cloth_fe.get(),
            has_rest ? &rest.model : nullptr));
        if (cloth->empty() || !cloth->fits(state.skeleton))
            cloth.reset();
        state.cloth = std::move(cloth);
        state.cloth_state = rig::ClothState{};
    } catch (...) {
        state.cloth.reset();
    }
}

rig::ClothEnvironment cloth_wind() noexcept {
    weather::Settings settings;
    if (weather_runtime::panel_settings(settings))
        return rig::cloth_environment(settings.enabled(), settings.wind_direction,
                                      settings.wind_speed, settings.gusts);
    return rig::cloth_environment(false, 0.0f, 0.0f, 1.0f);
}

bool cloth_ticking(const RigState& state, const rig::Pose* pose) noexcept {
    if (!state.cloth)
        return false;
    const rig::ClothSettings settings = pose ? pose->cloth : rig::ClothSettings{};
    if (!settings.enabled)
        return state.cloth_live;
    if (rig::cloth_shot_cut(gClothClock.shot_live, gClothClock.shot, state.cloth_from_shot,
                       state.cloth_shot_time))
        return true;
    const auto aclk = anim_clock();
    const bool anim_live = !gClothClock.shot_live && aclk.running &&
                           (aclk.playing || aclk.scrubbing);
    if (anim_live && (!state.cloth_from_anim || aclk.time < state.cloth_anim_time - 1e-4 ||
                      aclk.time - state.cloth_anim_time > 0.5))
        return true;
    if (settings.freeze)
        return !state.cloth_live;
    return !state.cloth_live || !state.cloth_state.settled;
}

bool poll_constraints(RigState& state) noexcept {
    if (!state.constraints_pending || !state.shape)
        return false;
    std::shared_ptr<const rig::ConstraintRig> bound;
    std::shared_ptr<const rig::ClothFeModel> fe;
    switch (clip_service::constraints(state.shape, bound, &fe)) {
    case clip_service::State::Loading:
        return false;
    case clip_service::State::Failed:
        state.constraints_pending = false;
        return false;
    case clip_service::State::Ready:
        break;
    }
    state.constraints_pending = false;
    bool muzzles = false;
    if (bound && bound->fits(state.skeleton))
        for (std::size_t slot = 0; slot < rig::kMuzzleCount; ++slot) {
            state.muzzles[slot] = bound->muzzles[slot];
            if (bound->muzzles[slot].bone >= 0)
                muzzles = true;
        }
    const bool rules = bound && !bound->empty() && bound->fits(state.skeleton);
    if (!rules && !fe && !muzzles)
        return false;
    if (rules) {
        state.constraints = std::move(bound);
        state.twist = rig::TwistHistory{};
    }
    state.cloth_fe = std::move(fe);
    build_cloth(state);
    return true;
}

bool poll_mesh_groups(RigState& state) noexcept {
    if (!state.mesh_pending || !state.shape)
        return false;
    std::shared_ptr<const rig::MeshGroups> groups;
    clip_service::State result = clip_service::State::Failed;
    try {
        result = clip_service::mesh_groups(state.shape->model, groups);
    } catch (...) {
        result = clip_service::State::Failed;
    }
    if (result == clip_service::State::Loading)
        return false;
    state.mesh_pending = false;
    if (result != clip_service::State::Ready || !groups)
        return false;
    state.mesh = std::move(groups);
    return true;
}

rig::TwistHistory* twist_history(RigState& state, const ClipFrame* clip, bool idle) noexcept {
    if (!state.constraints || !clip || !clip->active || !clip->id) {
        state.twist_clip = 0;
        state.twist_from_timeline = false;
        state.twist_revision = 0;
        return nullptr;
    }
    constexpr double kLongestStep = 0.5;
    const double t = clip->from_timeline ? clip->timeline_time : clip->time;
    const bool continues =
        state.twist_idle == idle && state.twist_from_timeline == clip->from_timeline &&
        (clip->from_timeline ? state.twist_revision == clip->timeline_revision
                             : state.twist_clip == clip->id) &&
        t >= state.twist_time && t - state.twist_time <= kLongestStep;
    if (!continues)
        state.twist.reset();
    state.twist_clip = clip->id;
    state.twist_time = t;
    state.twist_idle = idle;
    state.twist_from_timeline = clip->from_timeline;
    state.twist_revision = clip->timeline_revision;
    return &state.twist;
}

bool constraints_enabled() noexcept {
    wchar_t value[8]{};
    const DWORD length =
        GetEnvironmentVariableW(L"DOLLY_RIG_CONSTRAINTS", value, DWORD(std::size(value)));
    return !(length == 1 && value[0] == L'0');
}

void solve_freeze(const RigState& state, const rig::Skeleton& shown,
                  const std::vector<rig::Quat>& deltas, const rig::Pose* pose, bool idle,
                  std::uint32_t uid) {
    std::vector<rig::BoneTransform> model;
    if (!rig::solve_model(shown, deltas, model))
        return;
    std::vector<rig::Quat> local;
    rig::local_rotations(shown.parents, model, local);
    const rig::Skeleton& base = idle ? state.idle : state.skeleton;
    std::vector<char> skip(base.size(), 0);
    for (const auto& a : state.attach)
        if (a.bone >= 0 && std::size_t(a.bone) < skip.size())
            skip[std::size_t(a.bone)] = 1;
    for (std::size_t i = 0; i < skip.size(); ++i) {
        const int parent = base.parents[i];
        if (parent >= 0 && skip[std::size_t(parent)])
            skip[i] = 1;
    }
    std::vector<char> keep_own(base.size(), 0);
    auto mark_live = [&](int bone) {
        if (bone >= 0 && std::size_t(bone) < skip.size() && !skip[std::size_t(bone)])
            keep_own[std::size_t(bone)] = 1;
    };
    if (state.constraints && state.constraints->fits(base)) {
        for (std::size_t i = 0; i < skip.size(); ++i)
            if (state.constraints->constrained[i] && !skip[i])
                keep_own[i] = 1;
    }
    if (pose && !pose->details_default() && state.expressions.fits(base)) {
        const auto& exp = state.expressions;
        for (int side = 0; side < 2; ++side) {
            const bool hand_active =
                pose->detail(rig::hand_detail(side, 0)) != 0 ||
                pose->detail(rig::hand_detail(side, 1)) != 0 ||
                pose->detail(rig::hand_detail(side, 2)) != 0 ||
                pose->detail(rig::hand_detail(side, 3)) != 0;
            if (!hand_active)
                continue;
            for (const auto& chain : exp.hands[side].fingers)
                for (int j = 0; j < chain.count; ++j)
                    mark_live(chain.bones[j]);
        }
        const rig::FaceLive face = rig::face_live(*pose, exp);
        if (face.eyes) {
            mark_live(exp.face.eyes[0]);
            mark_live(exp.face.eyes[1]);
        }
        if (face.jaw)
            mark_live(exp.face.jaw);
        if (face.tongue)
            for (int b : exp.face.tongue)
                mark_live(b);
        for (const auto& fb : exp.face.bones)
            if (face.parts[std::size_t(fb.part)])
                mark_live(fb.bone);
        if (pose->detail(rig::Detail::KrillYaw) != 0 || pose->detail(rig::Detail::KrillPitch) != 0) {
            mark_live(exp.krill.head);
            for (int b : exp.krill.neck)
                mark_live(b);
        }
        if (pose->detail(rig::Detail::KrillBend) != 0)
            for (int b : exp.krill.spine)
                mark_live(b);
        if (pose->detail(rig::Detail::KrillArms) != 0) {
            mark_live(exp.krill.arm_upper[0]);
            mark_live(exp.krill.arm_upper[1]);
        }
        if (pose->detail(rig::Detail::WingFlap) != 0 || pose->detail(rig::Detail::WingFold) != 0) {
            for (int side = 0; side < 2; ++side) {
                for (int j = 0; j < exp.wings.count[side]; ++j)
                    mark_live(exp.wings.bones[side][j]);
                for (int r = 0; r < exp.wings.rib_count[side]; ++r)
                    mark_live(exp.wings.ribs[side][r]);
            }
        }
        if (pose->detail(rig::Detail::TailCurl) != 0 || pose->detail(rig::Detail::TailSway) != 0)
            for (int b : exp.tail)
                mark_live(b);
    }
    std::vector<rig::BoneOverride> own;
    for (std::size_t i = 0; i < skip.size(); ++i) {
        if (!keep_own[i] || skip[i])
            continue;
        skip[i] = 1;
        if (i >= deltas.size())
            continue;
        const float w = std::min(1.0f, std::fabs(rig::quat_normalize(deltas[i]).w));
        if (2.0f * std::acos(w) * 57.29578f <= rig::kFreezeMinDeg)
            continue;
        rig::BoneAngles angles = rig::quat_angles(deltas[i]);
        for (float* v : {&angles.pitch, &angles.yaw, &angles.roll})
            *v = std::clamp(*v, -rig::kBoneAngleLimit, rig::kBoneAngleLimit);
        if (!angles.zero() && own.size() < rig::kFreezeCap / 2)
            own.push_back({rig::bone_key(base.names[i]), angles});
    }
    auto bones = rig::freeze_overrides(base, state.classes, local, skip,
                                       rig::kFreezeCap - own.size());
    bones.insert(bones.end(), own.begin(), own.end());
    std::sort(bones.begin(), bones.end(),
              [](const rig::BoneOverride& a, const rig::BoneOverride& b) { return a.key < b.key; });
    std::lock_guard<std::mutex> lock(gClipMutex);
    gFreezeBones = std::move(bones);
    gFreezeReadyUid = uid;
}

void solve_cloth(RigState& state, std::uint32_t uid, const rig::Pose* pose,
                 const ClipFrame* clip, bool idle, const rig::BoneTransform& root,
                 std::vector<rig::BoneTransform>& model) noexcept {
    state.cloth_live = false;
    if (!state.cloth)
        return;
    const rig::ClothSettings settings = pose ? pose->cloth : rig::ClothSettings{};
    const double now = wall_seconds();
    const ClothClock clock = gClothClock;
    const std::uint32_t tick = gTicks.load(std::memory_order_relaxed);
    constexpr double kLongestStep = 0.5;
    const auto aclk = anim_clock();
    const bool anim_live = !clock.shot_live && aclk.running && (aclk.playing || aclk.scrubbing);
    const bool anim_cut =
        anim_live && (!state.cloth_from_anim || aclk.time < state.cloth_anim_time - 1e-4 ||
                      aclk.time - state.cloth_anim_time > kLongestStep);
    rig::ClothStep step;
    if (anim_live) {
        // Tie cloth step directly to the animation clock so loop wraps snap
        // cleanly to rest instead of whipping cloth with teleport velocity.
        step.dt = anim_cut ? 0.0f
                           : float(std::clamp(aclk.time - state.cloth_anim_time, 0.0, 0.25));
    } else {
        step.dt = rig::cloth_step_seconds(clock.shot_live, clock.shot, clock.moving, clock.replay,
                                          now, state.cloth_from_shot, state.cloth_shot_time,
                                          state.cloth_at, state.cloth_tick == tick,
                                          clock.timescale);
    }
    step.pose = pose;
    const std::uint32_t clip_id = clip && clip->active ? clip->id : 0u;
    const bool from_timeline = clip_id && clip->from_timeline;
    const std::uint32_t timeline_rev = from_timeline ? clip->timeline_revision : 0u;
    const double clip_time = clip_id ? (from_timeline ? clip->timeline_time : clip->time) : -1.0;
    const bool same_source = from_timeline
                                 ? (state.cloth_from_timeline &&
                                    state.cloth_revision == timeline_rev)
                                 : (!state.cloth_from_timeline && clip_id == state.cloth_clip);
    step.cut = rig::cloth_shot_cut(clock.shot_live, clock.shot, state.cloth_from_shot,
                              state.cloth_shot_time) ||
               anim_cut || !same_source || idle != state.cloth_idle ||
               (clip_id && (clip_time < state.cloth_time ||
                            clip_time - state.cloth_time > kLongestStep));
    const bool posed = pose && (pose->edited() || pose->ik.active());
    step.cut = step.cut || (state.cloth_posed && !posed);
    state.cloth_posed = posed;
    std::uint32_t expected = uid;
    if (gClothResetUid.compare_exchange_strong(expected, 0, std::memory_order_acq_rel))
        state.cloth_state.reset();
    state.cloth_clip = clip_id;
    state.cloth_time = clip_time;
    state.cloth_idle = idle;
    state.cloth_from_timeline = from_timeline;
    state.cloth_revision = timeline_rev;
    state.cloth_at = now;
    state.cloth_from_shot = clock.shot_live;
    state.cloth_shot_time = clock.shot_live ? clock.shot : -1.0;
    state.cloth_from_anim = anim_live;
    state.cloth_anim_time = anim_live ? aclk.time : -1.0;
    state.cloth_tick = tick;
    state.cloth_live =
        rig::apply_cloth(*state.cloth, settings, cloth_wind(), step, root, model, state.cloth_state);
}

bool view_camera(double out[3]) noexcept;
const rig::Pose* attached_pose(std::uint32_t uid) noexcept;

std::shared_ptr<const Config> gLookHold;
const Config* gLookConfig = nullptr;

void set_look_config(const std::shared_ptr<const Config>& hold, const Config* config) noexcept {
    gLookHold = hold;
    gLookConfig = hold ? config : nullptr;
}

bool look_position(const rig::Pose& pose, std::uint32_t self, double out[3]) noexcept {
    const rig::LookAim& aim = pose.look_aim;
    if (aim.mode == rig::LookMode::Point) {
        for (int axis = 0; axis < 3; ++axis)
            out[axis] = aim.point[axis];
        return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    }
    if (aim.mode == rig::LookMode::Object) {
        if (!gLookConfig || !aim.uid || aim.uid == self)
            return false;
        const Item* target = gLookConfig->find(aim.uid);
        if (!target)
            return false;
        if (const Owned* owned = find_owned(aim.uid); owned && owned->rig) {
            rig::PropAttach head{};
            head.parent = aim.uid;
            head.point = rig::AttachPoint::Head;
            rig::BoneTransform frame{};
            if (rig::resolve_attach_frame(head, owned->rig->skeleton.names,
                                          owned->rig->world_frames, owned->rig->attach_frames,
                                          owned->rig->attach_valid, frame)) {
                for (int axis = 0; axis < 3; ++axis)
                    out[axis] = frame.position[axis];
                return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
            }
        }
        if (const rig::Pose* attach_pose = attached_pose(aim.uid); attach_pose) {
            const rig::PropAttach& attach = attach_pose->attach;
            rig::BoneTransform frame{};
            frame.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
            const Owned* parent = find_owned(attach.parent);
            const Item* parent_item = gLookConfig->find(attach.parent);
            const bool on_rig =
                parent && parent->rig &&
                rig::resolve_attach_frame(attach, parent->rig->skeleton.names,
                                          parent->rig->world_frames, parent->rig->attach_frames,
                                          parent->rig->attach_valid, frame);
            if (!on_rig && parent_item) {
                scene_sandbox::Transform transform{};
                if (scene_sandbox::build_transform(*parent_item, transform)) {
                    for (int axis = 0; axis < 3; ++axis)
                        frame.position[axis] = transform.position[axis];
                    frame.scale = transform.scale;
                    frame.rotation = {transform.quat[0], transform.quat[1], transform.quat[2],
                                      transform.quat[3]};
                }
            }
            rig::BoneTransform world{};
            if (rig::attached_world(frame, target->position, target->angles, target->scale,
                                    world)) {
                for (int axis = 0; axis < 3; ++axis)
                    out[axis] = world.position[axis];
                return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
            }
        }
        for (int axis = 0; axis < 3; ++axis)
            out[axis] = target->position[axis];
        if (target->rig())
            out[2] += kLookHeadHeight * double(target->scale);
        return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    }
    return view_camera(out);
}

bool view_camera(double out[3]) noexcept {
    if (!gViewCameraSet.load(std::memory_order_acquire))
        return false;
    const std::uint32_t tick = gTicks.load(std::memory_order_relaxed);
    if (tick - gViewCameraStamp.load(std::memory_order_acquire) > kViewCameraTicks)
        return false;
    for (int axis = 0; axis < 3; ++axis)
        out[axis] = gViewCamera[axis].load(std::memory_order_relaxed);
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

bool look_moved(const RigState& state, const rig::Pose* pose, std::uint32_t uid) noexcept {
    if (!pose || !pose->looking() || !(state.expressions.features & rig::kFeatureEyes))
        return state.look_live;
    double camera[3];
    if (!look_position(*pose, uid, camera))
        return state.look_live;
    if (!state.look_live)
        return true;
    const double dx = camera[0] - state.look_camera[0], dy = camera[1] - state.look_camera[1],
                 dz = camera[2] - state.look_camera[2];
    return dx * dx + dy * dy + dz * dz > kLookResolve * kLookResolve;
}

std::shared_ptr<RigInfo> solve_rig(RigState& state, const Item& item, const ClipFrame* clip,
                                   bool want_info, bool& solved) noexcept {
    solved = false;
    scene_sandbox::Transform transform{};
    if (!scene_sandbox::build_transform(item, transform))
        return {};
    rig::BoneTransform root{};
    for (int axis = 0; axis < 3; ++axis)
        root.position[axis] = transform.position[axis];
    root.scale = transform.scale;
    root.rotation = {transform.quat[0], transform.quat[1], transform.quat[2], transform.quat[3]};
    rig::Pose keyed;
    const rig::Pose* pose = shown_pose(item.uid, keyed, &state);
    try {
        const bool bind_preview = rig::shows_bind(pose);
        state.bind_shown = bind_preview;
        if (bind_preview) {
            pose = nullptr;
            clip = nullptr;
            state.clip_driving_legs = false;
        }
        rig::Pose dragged;
        if (!bind_preview && gBoneDragLive.active && gBoneDragLive.uid == item.uid) {
            if (pose)
                dragged = *pose;
            dragged.set_bone(gBoneDragLive.key, {gBoneDragLive.angles[0], gBoneDragLive.angles[1],
                                                 gBoneDragLive.angles[2]});
            pose = &dragged;
        }
        if (!bind_preview && gIkDragLive.active && gIkDragLive.uid == item.uid &&
            gIkDragLive.pelvis) {
            if (pose && pose != &dragged)
                dragged = *pose;
            dragged.ik.pelvis_z = rig::quantize_pelvis(gIkDragLive.pelvis_z);
            pose = &dragged;
        } else if (!bind_preview && gIkDragLive.active && gIkDragLive.uid == item.uid &&
                   std::size_t(gIkDragLive.limb) < rig::kLimbCount) {
            if (pose && pose != &dragged)
                dragged = *pose;
            rig::LimbTarget& limb = dragged.ik.limbs[std::size_t(gIkDragLive.limb)];
            limb.enabled = true;
            if (gIkDragLive.pole_mode) {
                limb.pole_mode = rig::PoleMode::Position;
                for (int axis = 0; axis < 3; ++axis)
                    limb.pole[axis] = gIkDragLive.pole[axis];
                limb.pole_space = rig::IkSpace::Model;
                limb.pole_space_uid = 0;
                limb.pole_space_bone = 0;
            } else {
                for (int axis = 0; axis < 3; ++axis)
                    limb.target[axis] = gIkDragLive.target[axis];
                limb.roll = rig::quantize_ik_roll(gIkDragLive.roll);
                limb.target_space = rig::IkSpace::Model;
                limb.target_space_uid = 0;
                limb.target_space_bone = 0;
            }
            pose = &dragged;
        }
        if (!bind_preview && gFaceDragLive.active && gFaceDragLive.uid == item.uid) {
            if (pose && pose != &dragged)
                dragged = *pose;
            dragged.details = gFaceDragLive.details;
            pose = &dragged;
        }
        const auto dense_bundle_solve = editor_dense_anim_snapshot();
        const bool dense_active =
            dense_bundle_solve && dense_bundle_solve->find(item.uid) != nullptr;
        const bool idle = !dense_active && pose && pose->preset == rig::Preset::Idle &&
                          state.has_idle();
        const bool clipped = clip && clip->active && clip->base && clip->attach;
        // A playing clip owns the legs: Pin feet (leg IK, and the pelvis lock
        // that comes with it when no arm is pinned) is bypassed while it runs,
        // so a walk or run never drags its feet back to the pinned spot. Arm
        // IK still applies; a paused, frozen or cleared clip pins as before.
        rig::Pose unpinned;
        const bool clip_driving_legs = clipped && clip->playing && clip->drives_legs;
        state.clip_driving_legs = clip_driving_legs;
        if (clip_driving_legs && pose && rig::without_leg_pins(*pose, unpinned))
            pose = &unpinned;
        const rig::BoneTransform object_root = root;
        root = rig::posed_root(root, pose);
        const rig::Skeleton& base = clipped ? *clip->base : idle ? state.idle : state.skeleton;
        // Under a clip the quick controls and the Krill, wing and tail axes
        // ride from the upright bind pose onto the clip's posed frame, so a
        // pitched, diving or rolling clip keeps Arm raise lifting toward the
        // head; Bind and Idle keep the model axes exactly. Face controls carry
        // the head's posed orientation on Idle as well, so heroes whose Idle
        // turns the head (Ivy, Vyper, Rem) keep Jaw and Tongue aligned.
        const rig::Skeleton* upright = clipped ? &state.skeleton : nullptr;
        const rig::Skeleton* face_reference = (clipped || idle) ? &state.skeleton : nullptr;
        const bool details = pose && !pose->details_default() && state.expressions.fits(base);
        const rig::Skeleton& shown =
            details && rig::shape_skeleton(base, state.skeleton, state.expressions, *pose,
                                           state.shaped, face_reference)
                ? state.shaped
                : base;
        rig::LookTarget look;
        state.look_live = false;
        if (details && pose->looking() && (state.expressions.features & rig::kFeatureEyes)) {
            double camera[3];
            if (look_position(*pose, item.uid, camera) && rig::look_target(root, camera, look)) {
                for (int axis = 0; axis < 3; ++axis)
                    state.look_camera[axis] = camera[axis];
                state.look_live = true;
            }
        }
        auto deltas =
            pose && pose->edited()
                ? rig::character_deltas(shown, state.map, details ? &state.expressions : nullptr,
                                        *pose, look.valid ? &look : nullptr, upright,
                                        face_reference)
                : std::vector<rig::Quat>{};
        static const std::vector<rig::Attachment> kNone;
        const std::vector<rig::Attachment>& attach =
            clipped ? *clip->attach : idle ? state.attach : kNone;
        // Limb IK after every rotation layer and before the constraints: the
        // pelvis offset moves the skeleton FK runs on, the limbs fold their
        // turns into the deltas, and twist bones, weapons, fingers and cloth
        // follow like any other pose. The report feeds the drawer's zero-pop
        // start and the viewport handles.
        const rig::Skeleton* posed_on = &shown;
        rig::IkReport ik_report;
        std::vector<rig::Quat> ik_before;
        bool ik_solved = false;
        if (state.ik.fits(shown)) {
            if (pose && pose->ik.active()) {
                if (want_info)
                    ik_before = deltas;
                rig::LimbIk resolved_ik = pose->ik;
                auto resolve_space_frame = [&](rig::IkSpace space, std::uint32_t ref_uid,
                                               std::uint32_t ref_bone,
                                               rig::BoneTransform& frame_out) -> bool {
                    if (space == rig::IkSpace::Model) {
                        frame_out = root;
                        return true;
                    }
                    if (space == rig::IkSpace::World) {
                        frame_out = rig::BoneTransform{};
                        return true;
                    }
                    if (space == rig::IkSpace::Pelvis) {
                        if (state.ik.pelvis >= 0 && std::size_t(state.ik.pelvis) < shown.size()) {
                            int chain[32]{};
                            int depth = 0;
                            for (int b = state.ik.pelvis;
                                 b >= 0 && std::size_t(b) < shown.size() && depth < 32;
                                 b = shown.parents[std::size_t(b)]) {
                                chain[depth++] = b;
                            }
                            rig::BoneTransform model_tf{};
                            for (int ci = depth - 1; ci >= 0; --ci) {
                                const std::size_t bi = std::size_t(chain[ci]);
                                rig::BoneTransform local = shown.bind_local[bi];
                                if (bi < deltas.size()) {
                                    local.rotation = rig::quat_normalize(
                                        rig::quat_multiply(deltas[bi], local.rotation));
                                }
                                model_tf = rig::concat(model_tf, local);
                            }
                            model_tf.position[2] += resolved_ik.pelvis_z;
                            frame_out = rig::concat(root, model_tf);
                            frame_out.rotation = rig::quat_normalize(frame_out.rotation);
                            return true;
                        }
                        frame_out = root;
                        return true;
                    }
                    if (space == rig::IkSpace::Object && ref_uid != 0 && ref_uid != item.uid) {
                        for (std::size_t li = 0; li < gLiveCount; ++li) {
                            if (gLive[li].state.uid != ref_uid)
                                continue;
                            if (ref_bone != 0 && gLive[li].rig) {
                                const auto& prig = *gLive[li].rig;
                                for (std::size_t bi = 0;
                                     bi < prig.skeleton.names.size() && bi < prig.world_frames.size();
                                     ++bi) {
                                    if (rig::bone_key(prig.skeleton.names[bi]) == ref_bone) {
                                        frame_out = prig.world_frames[bi];
                                        return true;
                                    }
                                }
                            }
                            scene_sandbox::Item tmp_item{};
                            for (int a = 0; a < 3; ++a) {
                                tmp_item.position[a] = gLive[li].state.position[a];
                                tmp_item.angles[a] = gLive[li].state.angles[a];
                            }
                            tmp_item.scale = gLive[li].state.scale;
                            scene_sandbox::Transform ptf{};
                            if (scene_sandbox::build_transform(tmp_item, ptf)) {
                                frame_out = rig::BoneTransform{};
                                for (int a = 0; a < 3; ++a)
                                    frame_out.position[a] = ptf.position[a];
                                frame_out.rotation = {ptf.quat[0], ptf.quat[1], ptf.quat[2],
                                                      ptf.quat[3]};
                                frame_out.scale = ptf.scale;
                                return true;
                            }
                            break;
                        }
                    }
                    return false;
                };
                for (std::size_t limb_i = 0; limb_i < rig::kLimbCount; ++limb_i) {
                    auto& lt = resolved_ik.limbs[limb_i];
                    if (!lt.enabled)
                        continue;
                    if (lt.target_space != rig::IkSpace::Model) {
                        rig::BoneTransform src_tf{};
                        float model_pt[3]{};
                        if (resolve_space_frame(lt.target_space, lt.target_space_uid,
                                                lt.target_space_bone, src_tf) &&
                            rig::ik_space_convert_point(src_tf, root, lt.target, model_pt)) {
                            for (int a = 0; a < 3; ++a)
                                lt.target[a] = model_pt[a];
                        }
                    }
                    if (lt.pole_mode == rig::PoleMode::Position &&
                        lt.pole_space != rig::IkSpace::Model) {
                        rig::BoneTransform src_tf{};
                        float model_pole[3]{};
                        if (resolve_space_frame(lt.pole_space, lt.pole_space_uid,
                                                lt.pole_space_bone, src_tf) &&
                            rig::ik_space_convert_point(src_tf, root, lt.pole, model_pole)) {
                            for (int a = 0; a < 3; ++a)
                                lt.pole[a] = model_pole[a];
                        }
                    }
                }
                if (rig::apply_limb_ik(shown, attach, state.ik, resolved_ik, deltas, state.lifted,
                                       &ik_report)) {
                    posed_on = &state.lifted;
                    ik_solved = true;
                }
            } else if (want_info) {
                rig::limb_report(shown, attach, state.ik, deltas, 0.0f, ik_report);
            }
        }
        rig::TwistHistory* history = twist_history(state, clipped ? clip : nullptr, idle);
        rig::ConstrainedSolve constrained;
        if (!rig::solve_constrained(*posed_on, deltas, attach, state.constraints.get(), history,
                                    constrained, want_info) ||
            constrained.model.size() != state.matrices.size())
            return {};
        if (bind_preview) {
            state.cloth_live = false;
            state.cloth_state = rig::ClothState{};
            state.pre_cloth_valid = false;
        } else {
            if (!clipped) {
                state.pre_cloth_model = constrained.model;
                state.pre_cloth_root = root;
                state.pre_cloth_idle = idle;
                state.pre_cloth_valid = true;
            } else {
                state.pre_cloth_valid = false;
            }
            solve_cloth(state, item.uid, pose, clipped ? clip : nullptr, idle, root,
                        constrained.model);
        }
        rig::BoneTransform world_root = root;
        world_root.rotation = rig::quat_normalize(world_root.rotation);
        state.world_frames.resize(constrained.model.size());
        for (std::size_t bone = 0; bone < constrained.model.size(); ++bone) {
            rig::BoneTransform frame = rig::concat(world_root, constrained.model[bone]);
            state.matrices[bone] = rig::to_matrix(frame);
            frame.rotation = rig::quat_normalize(frame.rotation);
            state.world_frames[bone] = frame;
        }
        state.attach_valid = 0;
        for (std::size_t point = 0; point < rig::kAttachPointCount; ++point) {
            const int bone = rig::attach_bone(state.map, rig::AttachPoint(point));
            if (bone < 0 || std::size_t(bone) >= constrained.model.size())
                continue;
            rig::BoneTransform frame = rig::concat(world_root, constrained.model[std::size_t(bone)]);
            frame.rotation = rig::quat_normalize(frame.rotation);
            state.attach_frames[point] = frame;
            state.attach_valid |= 1u << point;
        }
        // Muzzle sockets: the bone's world frame times the authored offset.
        state.muzzle_valid = state.muzzle_authored = 0;
        for (std::size_t slot = 0; slot < rig::kMuzzleCount; ++slot) {
            const rig::BoundMuzzle& muzzle = state.muzzles[slot];
            if (muzzle.bone < 0 || std::size_t(muzzle.bone) >= constrained.model.size())
                continue;
            rig::BoneTransform local{};
            for (int axis = 0; axis < 3; ++axis)
                local.position[axis] = muzzle.position[axis];
            local.rotation = muzzle.rotation;
            rig::BoneTransform frame = rig::concat(
                rig::concat(world_root, constrained.model[std::size_t(muzzle.bone)]), local);
            frame.rotation = rig::quat_normalize(frame.rotation);
            state.muzzle_frames[slot] = frame;
            state.muzzle_valid |= 1u << slot;
            if (muzzle.authored)
                state.muzzle_authored |= 1u << slot;
        }
        std::vector<rig::Quat> frames;
        if (want_info) {
            frames.resize(constrained.frames.size());
            for (std::size_t bone = 0; bone < frames.size(); ++bone)
                frames[bone] = rig::quat_normalize(
                    rig::quat_multiply(world_root.rotation, constrained.frames[bone]));
        }
        solved = true;
        if (gFreezeUid.load(std::memory_order_acquire) == item.uid && bind_preview) {
            gFreezeUid.store(0, std::memory_order_release);
        } else if (gFreezeUid.load(std::memory_order_acquire) == item.uid) {
            const auto plain = pose && pose->edited()
                                   ? rig::pose_deltas(base, state.map, *pose, upright)
                                   : std::vector<rig::Quat>{};
            solve_freeze(state, base, plain, pose, idle, item.uid);
            gFreezeUid.store(0, std::memory_order_release);
        }
        if (!want_info)
            return {};
        auto info = std::make_shared<RigInfo>();
        info->idle_available = state.has_idle();
        info->preset = bind_preview ? rig::Preset::Bind : rig::kPosed;
        info->clip_driving_legs = clip_driving_legs;
        info->uid = item.uid;
        info->names = state.skeleton.names;
        info->classes = state.classes;
        info->parents = state.skeleton.parents;
        info->control_mask = rig::control_mask(state.map);
        info->clip_shape = state.shape;
        info->world_origins.resize(state.matrices.size() * 3);
        for (std::size_t bone = 0; bone < state.matrices.size(); ++bone)
            for (int axis = 0; axis < 3; ++axis)
                info->world_origins[bone * 3 + axis] = state.matrices[bone].m[axis][3];
        if (state.constraints)
            info->constrained = state.constraints->constrained;
        if (state.cloth) {
            for (std::size_t kind = 0; kind < std::size_t(rig::ClothKind::Count); ++kind)
                info->cloth_pieces[kind] = state.cloth->trees[kind];
            info->cloth_nodes = std::uint32_t(state.cloth->nodes.size());
        }
        info->cloth_live = state.cloth_live;
        info->detail_features = state.expressions.features;
        if (gMorphReady && state.morph_rig.usable())
            info->detail_features |= state.morph_rig.features;
        info->looking = state.look_live;
        info->ik_mask = state.ik.mask();
        info->ik_solved = ik_report.solved;
        std::memcpy(info->ik_fk_end, ik_report.fk_end, sizeof(info->ik_fk_end));
        std::memcpy(info->ik_natural_roll, ik_report.natural_roll, sizeof(info->ik_natural_roll));
        std::memcpy(info->ik_end, ik_report.end, sizeof(info->ik_end));
        std::memcpy(info->ik_elbow, ik_report.elbow, sizeof(info->ik_elbow));
        std::memcpy(info->ik_pole_dir, ik_report.pole_dir, sizeof(info->ik_pole_dir));
        std::memcpy(info->ik_limb_length, ik_report.limb_length, sizeof(info->ik_limb_length));
        if (!state.bind_model.empty()) {
            info->face_pins = rig::resolve_face_pins(state.skeleton, state.bind_model,
                                                     state.world_frames, state.expressions, pose,
                                                     info->detail_features);
        }
        if (ik_solved && pose) {
            for (std::size_t limb = 0; limb < rig::kLimbCount; ++limb)
                if (ik_report.solved & (1u << limb))
                    info->ik_bake[limb] = rig::bake_limb(shown, state.ik, rig::Limb(limb),
                                                         ik_before, deltas, *pose);
        }
        for (int axis = 0; axis < 3; ++axis)
            info->root_position[axis] = world_root.position[axis];
        info->root_rotation = world_root.rotation;
        info->root_scale = world_root.scale;
        for (int axis = 0; axis < 3; ++axis)
            info->object_position[axis] = object_root.position[axis];
        info->object_rotation = rig::quat_normalize(object_root.rotation);
        if (clip && clip->active) {
            const float local[3]{clip->travel[0] * world_root.scale,
                                 clip->travel[1] * world_root.scale, 0.0f};
            float world[3]{};
            rig::quat_rotate(world_root.rotation, local, world);
            if (std::isfinite(world[0]) && std::isfinite(world[1]) && std::isfinite(world[2]) &&
                world[0] * world[0] + world[1] * world[1] + world[2] * world[2] > 0.25f) {
                for (int axis = 0; axis < 3; ++axis)
                    info->root_motion_world[axis] = world[axis];
                info->has_root_motion_offset = true;
            }
        }
        std::memcpy(info->attach_frames, state.attach_frames, sizeof(info->attach_frames));
        info->attach_valid = state.attach_valid;
        std::memcpy(info->muzzle_frames, state.muzzle_frames, sizeof(info->muzzle_frames));
        info->muzzle_valid = state.muzzle_valid;
        info->muzzle_authored = state.muzzle_authored;
        info->bone_frames = state.world_frames;
        if (state.bind_model_rot.size() == constrained.model.size()) {
            info->body_frames.resize(constrained.model.size());
            for (std::size_t bone = 0; bone < constrained.model.size(); ++bone) {
                const rig::Quat delta = rig::quat_multiply(
                    rig::quat_normalize(constrained.model[bone].rotation),
                    rig::quat_conjugate(state.bind_model_rot[bone]));
                info->body_frames[bone] =
                    rig::quat_normalize(rig::quat_multiply(world_root.rotation, delta));
            }
        }
        info->mesh_supported = gMeshMaskReady;
        if (state.mesh) {
            info->mesh_loaded = true;
            info->mesh_groups = state.mesh->names;
            info->mesh_default = rig::spawn_mesh_default(state.mesh_spawn_valid,
                                                         state.mesh_spawn, state.mesh.get());
        }
        info->mesh_mask = state.mesh_written ? state.mesh_applied : info->mesh_default;
        if (frames.size() == state.matrices.size()) {
            info->frames.resize(frames.size() * 4);
            for (std::size_t bone = 0; bone < frames.size(); ++bone) {
                info->frames[bone * 4] = frames[bone].x;
                info->frames[bone * 4 + 1] = frames[bone].y;
                info->frames[bone * 4 + 2] = frames[bone].z;
                info->frames[bone * 4 + 3] = frames[bone].w;
            }
        }
        return info;
    } catch (...) {
        return {};
    }
}

// Solve the row's pose (bind pose when it has no DLYRIG01 entry), on its clip
// frame when one plays, into world-space bone matrices and write the
// animatable object's palette. With `force` false a held clip frame that has
// not changed is left alone. Returns whether the palette was written.
// The face morphs of `pose` (the shown pose, the timeline's keyed pose
// included; null is a neutral face) written into the object's flex values
// when they changed. The vector is re-checked against the controller count
// before every write.
void write_morphs(void* object, RigState& state, const rig::Pose* pose) noexcept {
    if (!gMorphReady || !state.morph_rig.usable())
        return;
    try {
        const std::size_t count = state.morph_rig.controllers.size();
        if (pose)
            rig::solve_morph_weights(state.morph_rig, *pose, state.morph_scratch);
        else
            state.morph_scratch.assign(count, 0.0f);
        if (state.morph_scratch.size() != count)
            return;
        if (state.morph_written && state.morph_scratch == state.morph_weights)
            return;
        float* data = nullptr;
        if (!flex_values(object, count, data) ||
            !write_flex_values(data, state.morph_scratch.data(), count)) {
            drop_morphs(state);
            return;
        }
        state.morph_weights = state.morph_scratch;
        state.morph_written = true;
    } catch (...) {
        drop_morphs(state);
    }
}

bool apply_rig_pose(Owned& owned, const Item& item, bool force = true) noexcept {
    if (!owned.object || !owned.rig)
        return false;
    RigState& state = *owned.rig;
    rig::Pose keyed;
    const rig::Pose* pose = shown_pose(item.uid, keyed, &state);
    const auto layer_stack = editor_anim_layers_snapshot();
    const auto dense_bundle = editor_dense_anim_snapshot();
    const std::uint32_t layers_seq = layer_stack ? layer_stack->sequence : 0;
    const std::uint32_t dense_seq = dense_bundle ? dense_bundle->sequence : 0;
    ClipFrame clip;
    const bool bind_preview = rig::shows_bind(pose);
    if (bind_preview) {
        if (!force && state.bind_shown && !state.animating && !state.cloth_live) {
            state.anim_solved = gAnimTime;
            state.anim_solved_revision = gAppliedAnimRevision;
            state.anim_solved_layers_seq = layers_seq;
            state.anim_solved_dense_seq = dense_seq;
            return false;
        }
    } else {
        evaluate_clip(state, item, pose, clip);
    }
    state.anim_solved = gAnimTime;
    state.anim_solved_revision = gAppliedAnimRevision;
    state.anim_solved_layers_seq = layers_seq;
    state.anim_solved_dense_seq = dense_seq;
    state.anim_had_timeline =
        (gAnim && (gAnim->has_strips(item.uid) || gAnim->has_poses(item.uid))) ||
        (layer_stack && layer_stack->has_layers(item.uid)) ||
        (dense_bundle && dense_bundle->find(item.uid) != nullptr);
    const bool restore = !clip.active && state.animating;
    const bool draping = cloth_ticking(state, pose) ||
                         gClothResetUid.load(std::memory_order_acquire) == item.uid ||
                         look_moved(state, pose, item.uid);
    // A strip that pauses (or starts playing) hands the legs back (or takes
    // them): re-solve now so Pin feet applies at once, and publish RigInfo
    // without waiting for the ~15 Hz throttle so the drawer follows. Mirrors
    // solve_rig's own test, so a steady clip never re-solves for it.
    const bool leg_ownership_changed =
        !bind_preview && ((clip.active && clip.base && clip.attach && clip.playing &&
                           clip.drives_legs) != state.clip_driving_legs);
    if (!force && clip.active && !clip.changed && !restore && !draping &&
        !leg_ownership_changed && gFreezeUid.load(std::memory_order_acquire) != item.uid) {
        publish_clip_status(clip.status);
        return false;
    }
    const bool drag_active_for_uid =
        (gBoneDragLive.active && gBoneDragLive.uid == item.uid) ||
        (gIkDragLive.active && gIkDragLive.uid == item.uid) ||
        (gFaceDragLive.active && gFaceDragLive.uid == item.uid);
    const bool cloth_only_tick =
        !force && !bind_preview && !clip.active && !restore && !leg_ownership_changed &&
        !drag_active_for_uid && gFreezeUid.load(std::memory_order_acquire) != item.uid &&
        !look_moved(state, pose, item.uid) && state.pre_cloth_valid &&
        state.pre_cloth_model.size() == state.matrices.size();
    if (cloth_only_tick) {
        scene_sandbox::Transform transform{};
        if (scene_sandbox::build_transform(item, transform)) {
            rig::BoneTransform root{};
            for (int axis = 0; axis < 3; ++axis)
                root.position[axis] = transform.position[axis];
            root.scale = transform.scale;
            root.rotation = {transform.quat[0], transform.quat[1], transform.quat[2],
                             transform.quat[3]};
            root = rig::posed_root(root, pose);
            const auto& prev = state.pre_cloth_root;
            const bool same_root =
                root.position[0] == prev.position[0] && root.position[1] == prev.position[1] &&
                root.position[2] == prev.position[2] && root.scale == prev.scale &&
                root.rotation.x == prev.rotation.x && root.rotation.y == prev.rotation.y &&
                root.rotation.z == prev.rotation.z && root.rotation.w == prev.rotation.w;
            if (same_root) {
                const bool was_cloth_live = state.cloth_live;
                state.cloth_scratch = state.pre_cloth_model;
                solve_cloth(state, item.uid, pose, nullptr, state.pre_cloth_idle, root,
                            state.cloth_scratch);
                rig::BoneTransform world_root = root;
                world_root.rotation = rig::quat_normalize(world_root.rotation);
                state.world_frames.resize(state.cloth_scratch.size());
                for (std::size_t bone = 0; bone < state.cloth_scratch.size(); ++bone) {
                    rig::BoneTransform frame = rig::concat(world_root, state.cloth_scratch[bone]);
                    state.matrices[bone] = rig::to_matrix(frame);
                    frame.rotation = rig::quat_normalize(frame.rotation);
                    state.world_frames[bone] = frame;
                }
                unsigned char* data = nullptr;
                if (!palette(owned.object, state.matrices.size(), data) ||
                    !write_palette(data, state.matrices.data(), state.matrices.size())) {
                    set_error(Error::CreateFailed,
                              "A character's bone palette no longer matches its skeleton.");
                    return false;
                }
                state.solved_tick = gTicks.load(std::memory_order_relaxed);
                refresh_posed_bounds(owned.object, state, item);
                if (was_cloth_live == state.cloth_live)
                    return true;
                // Cloth live flag transitioned: fall through once so RigInfo reflects it.
            }
        }
    }
    // A playing clip or a moving drape republishes the drawer's bone view at
    // ~15 Hz; any other still pose or active cinema target publishes every solve.
    const double now = wall_seconds();
    const bool moving = clip.active || (draping && !force);
    const bool cinema_target = item.uid && (item.uid == gCinemaLookAtUid.load(std::memory_order_relaxed) ||
                                            item.uid == gCinemaFocusUid.load(std::memory_order_relaxed) ||
                                            fx_target(item.uid));
    const bool want_info = !moving || force || cinema_target || leg_ownership_changed ||
                           now - state.info_at >= 0.066;
    bool solved = false;
    auto info = solve_rig(state, item, &clip, want_info, solved);
    if (!solved)
        return false;
    unsigned char* data = nullptr;
    if (!palette(owned.object, state.matrices.size(), data) ||
        !write_palette(data, state.matrices.data(), state.matrices.size())) {
        set_error(Error::CreateFailed, "A character's bone palette no longer matches its skeleton.");
        return false;
    }
    state.animating = clip.active;
    state.solved_tick = gTicks.load(std::memory_order_relaxed);
    rig::Pose morph_dragged;
    const rig::Pose* morph_pose = bind_preview ? nullptr : pose;
    if (!bind_preview && gFaceDragLive.active && gFaceDragLive.uid == item.uid) {
        if (pose)
            morph_dragged = *pose;
        morph_dragged.details = gFaceDragLive.details;
        morph_pose = &morph_dragged;
    }
    write_morphs(owned.object, state, morph_pose);
    refresh_posed_bounds(owned.object, state, item);
    if (info) {
        if (!state.morph_rig.usable())
            info->detail_features = state.expressions.features;
        state.info_at = now;
        publish_rig_info(std::move(info));
    }
    if (clip.status.clip_id)
        publish_clip_status(clip.status);
    else
        erase_clip_status(item.uid);
    return true;
}

struct StageStep {
    double wall = 0.0;
    double replay = 0.0;
    bool moving = false;
    bool shot_live = false;
    double shot = -1.0;
    double timescale = 1.0;
};
StageStep advance_stage_clock() noexcept {
    StageStep result;
    const double wall = wall_seconds();
    result.timescale = stage_timescale();
    const double wall_step =
        gLastWall < 0.0 ? 0.0 : std::clamp(wall - gLastWall, 0.0, 0.1) * result.timescale;
    gLastWall = wall;
    const std::uint32_t tick = gTicks.load(std::memory_order_relaxed);
    const double shot = gShotTime.load(std::memory_order_acquire);
    const bool shot_live = shot >= 0.0 && std::isfinite(shot) &&
                           tick - gShotStamp.load(std::memory_order_acquire) <= 3u;
    const bool fresh = tick - gReplayStamp.load(std::memory_order_acquire) <= 3u;
    const bool moving = fresh && gReplayMoving.load(std::memory_order_acquire);
    const double replay = gReplayTime.load(std::memory_order_acquire);
    double step = wall_step;
    if (shot_live) {
        step = gLastShot >= 0.0 ? std::clamp(shot - gLastShot, 0.0, 0.25) : 0.0;
    } else if (moving && std::isfinite(replay) && gLastReplay >= 0.0) {
        step = std::clamp(replay - gLastReplay, 0.0, 0.25);
    }
    gLastShot = shot_live ? shot : -1.0;
    gLastReplay = moving && std::isfinite(replay) ? replay : -1.0;
    gStageTime += step;
    result.wall = wall_step;
    result.moving = moving;
    result.shot_live = shot_live;
    result.shot = shot_live ? shot : -1.0;
    result.replay = moving ? step : 0.0;
    return result;
}

void publish_anim_clock(bool playing, bool scrubbing, bool scrub_fx, bool shot,
                        bool replay) noexcept {
    std::lock_guard<std::mutex> lock(gAnimMutex);
    gAnimClockOut.active = gAnim && gAnim->active();
    gAnimClockOut.running = gAnim != nullptr;
    gAnimClockOut.time = gAnimTime;
    gAnimClockOut.playing = playing;
    gAnimClockOut.scrubbing = scrubbing;
    gAnimClockOut.fx_active = playing || (scrubbing && scrub_fx) || shot || replay;
    gAnimClockOut.shot = shot;
    gAnimClockOut.replay = replay;
    gAnimClockOut.sequence = gAnim ? gAnim->sequence : 0;
    gAnimClockOut.duration = gAnim ? gAnim->duration : anim::kDurationDefault;
    gAnimClockOut.loop = gAnim ? gAnim->loop : true;
}

void advance_anim_clock(const StageStep& step) noexcept {
    const std::uint32_t revision = gAnimRevision.load(std::memory_order_acquire);
    if (revision != gAppliedAnimRevision) {
        std::lock_guard<std::mutex> lock(gAnimMutex);
        gAnim = gAnimDesired;
        gAppliedAnimRevision = revision;
    }
    bool playing = false, scrubbing = false, scrub_fx = true, restart = false, loop_range = false;
    double scrub = 0.0, scrub_duration = 0.0, loop_in = 0.0, loop_out = 0.0;
    std::shared_ptr<const speed_curve::Map> speed_map;
    {
        std::lock_guard<std::mutex> lock(gAnimMutex);
        speed_map = gAnimSpeedCurve;
        playing = gAnimPlaying;
        scrubbing = gAnimScrubbing;
        scrub_fx = gAnimScrubFx;
        scrub = gAnimScrubTime;
        scrub_duration = gAnimScrubDuration;
        restart = gAnimRestart;
        loop_range = gAnimLoopRangeActive;
        loop_in = gAnimLoopStart;
        loop_out = gAnimLoopEnd;
        if (!playing)
            gAnimRestart = false;
    }
    // An empty timeline (no strip, key or cue; camera keys only) still runs
    // its clock over the whole duration: the playhead scrubs, plays and
    // loops, and the Anim camera lock previews the shot camera.
    if (!gAnim) {
        gAnimClockMoving = false;
        gAnimScrubbingLive = false;
        gAnimTime = 0.0;
        gAnimAdopted = 0;
        gAnimAdoptedPlayhead = 0.0;
        gAnimAdoptedEpoch = 0;
        publish_anim_clock(false, false, false, false, false);
        return;
    }
    const std::uint32_t tick = gTicks.load(std::memory_order_relaxed);
    const double shot = gShotTime.load(std::memory_order_acquire);
    const bool shot_live = shot >= 0.0 && std::isfinite(shot) &&
                           tick - gShotStamp.load(std::memory_order_acquire) <= 3u;
    const double duration = gAnim->duration;
    if (gAnim->sequence != gAnimAdopted) {
        const bool adopt = anim::adopts_playhead(gAnimAdopted != 0, gAnimAdoptedPlayhead,
                                                 gAnimAdoptedEpoch, gAnim->playhead,
                                                 gAnim->playhead_epoch);
        gAnimAdopted = gAnim->sequence;
        gAnimAdoptedPlayhead = gAnim->playhead;
        gAnimAdoptedEpoch = gAnim->playhead_epoch;
        if (adopt && !shot_live && !scrubbing && !step.moving && !playing)
            gAnimTime = gAnim->playhead;
    }
    const double play_end = anim::playback_end(*gAnim);
    double eff_start = 0.0;
    double eff_end = play_end;
    if (gAnim->loop && loop_range && std::isfinite(loop_in) && std::isfinite(loop_out) &&
        loop_out > loop_in + anim::kPlaybackEndMin) {
        eff_start = std::clamp(loop_in, 0.0, duration);
        eff_end = std::clamp(loop_out, eff_start + anim::kPlaybackEndMin, duration);
    }
    if (shot_live) {
        gAnimTime = anim::seek_time(shot, duration, gAnim->loop);
    } else if (scrubbing) {
        gAnimTime = scrub_duration > 0.0
                        ? std::clamp(scrub, 0.0, std::max(duration, scrub_duration))
                        : anim::seek_time(scrub, duration, gAnim->loop);
    } else if (step.moving) {
        bool ended = false;
        gAnimTime = anim::advance_playback_range(gAnimTime, step.replay, eff_start, eff_end,
                                                 duration, gAnim->loop, ended);
    } else if (playing) {
        if (restart) {
            {
                std::lock_guard<std::mutex> lock(gAnimMutex);
                gAnimRestart = false;
            }
            if (gAnim->loop && eff_start > 0.0) {
                if (gAnimTime < eff_start - 1e-3 || gAnimTime >= eff_end - 1e-3)
                    gAnimTime = eff_start;
            } else if (gAnimTime >= eff_end - 1e-3) {
                gAnimTime = 0.0;
            }
        }
        bool ended = false;
        const double delta = speed_map && !speed_map->empty()
                                 ? speed_map->advance(gAnimTime, step.wall) - gAnimTime
                                 : step.wall;
        gAnimTime = anim::advance_playback_range(gAnimTime, delta, eff_start, eff_end, duration,
                                                 gAnim->loop, ended);
        if (ended) {
            std::lock_guard<std::mutex> lock(gAnimMutex);
            gAnimPlaying = playing = false;
        }
    } else {
        gAnimTime = anim::seek_time(gAnimTime, duration, gAnim->loop);
    }
    gAnimClockMoving = !scrubbing && (playing || shot_live || step.moving);
    gAnimScrubbingLive = scrubbing;
    publish_anim_clock(playing, scrubbing, scrub_fx, shot_live, step.moving);
}

void reset_anim_transport() noexcept {
    std::lock_guard<std::mutex> lock(gAnimMutex);
    gAnimPlaying = false;
    gAnimRestart = false;
    gAnimScrubbing = false;
    gAnimScrubFx = true;
    gAnimScrubDuration = 0.0;
    gAnimClockOut.playing = gAnimClockOut.scrubbing = gAnimClockOut.replay = false;
    gAnimClockOut.fx_active = gAnimClockOut.shot;
}

bool apply_anim_moves(Config& config) noexcept {
    if (!gAnim || gAnim->moves.empty())
        return false;
    bool any = false;
    const std::uint32_t count =
        std::min<std::uint32_t>(config.count, std::uint32_t(scene_sandbox::kMaxItems));
    for (std::uint32_t index = 0; index < count; ++index) {
        Item& item = config.items[index];
        anim::MoveSample sample;
        if (!item.uid || !anim::evaluate_move(*gAnim, item.uid, gAnimTime, sample))
            continue;
        if (!scene_sandbox::apply_drag_override(config, item.uid, sample.position, sample.angles,
                                                sample.scale))
            continue;
        if (sample.visible)
            item.flags |= scene_sandbox::kRowVisible;
        else
            item.flags &= ~scene_sandbox::kRowVisible;
        if (item.plume() && sample.light) {
            item.intensity = std::clamp(sample.intensity, 0.0f, scene_sandbox::kPlumeDensityMax);
            for (int axis = 0; axis < 3; ++axis)
                item.color[axis] = std::clamp(sample.color[axis], 0.0f, 1.0f);
            item.radius = std::clamp(sample.radius, scene_sandbox::kPlumeRadiusMin,
                                     scene_sandbox::kPlumeRadiusMax);
            item.outer_cone = std::clamp(sample.outer_cone, scene_sandbox::kPlumeConeMin,
                                         scene_sandbox::kPlumeConeMax);
            item.softness = scene_sandbox::clamp_softness(sample.softness);
        } else if (item.is_light && sample.light) {
            item.intensity = std::clamp(sample.intensity, 0.0f, 100.0f);
            for (int axis = 0; axis < 3; ++axis)
                item.color[axis] = std::clamp(sample.color[axis], 0.0f, 1.0f);
            item.radius = std::clamp(sample.radius, anim::kRadiusMin, anim::kRadiusMax);
            item.outer_cone =
                std::clamp(sample.outer_cone, anim::kOuterConeMin, anim::kOuterConeMax);
            item.inner_cone = std::clamp(sample.inner_cone, 0.0f,
                                         std::min(anim::kInnerConeMax, item.outer_cone));
            item.softness = scene_sandbox::clamp_softness(sample.softness);
        }
        any = true;
    }
    return any;
}

// Evaluate active DLYCON01 Stage constraints at gAnimTime onto `config` in
// cycle-guarded topological order. Runs right after apply_anim_moves() so
// constrained props/lights/actors follow keyed targets and prop hand-offs live.
bool apply_stage_constraints(Config& config) noexcept {
    if (!gStageConstraints || gStageConstraints->constraint_count == 0)
        return false;
    const std::uint32_t count =
        std::min<std::uint32_t>(config.count, std::uint32_t(scene_sandbox::kMaxItems));
    if (count == 0)
        return false;
    try {
        std::unordered_map<std::uint32_t, stage_constraints::Transform> transforms;
        transforms.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            const Item& item = config.items[index];
            if (!item.uid)
                continue;
            stage_constraints::Transform tf{};
            for (int axis = 0; axis < 3; ++axis) {
                tf.position[axis] = item.position[axis];
                tf.angles[axis] = item.angles[axis];
            }
            transforms[item.uid] = tf;
        }
        auto anchor_resolver = [&](std::uint32_t target_uid, stage_constraints::Anchor anchor,
                                   const char* bone_name,
                                   const stage_constraints::Transform& base_target,
                                   stage_constraints::Transform& out_target) -> bool {
            if (anchor == stage_constraints::Anchor::Origin)
                return false;
            out_target = base_target;
            for (std::size_t li = 0; li < gLiveCount; ++li) {
                const Owned& owned = gLive[li];
                if (owned.state.uid != target_uid || !owned.rig)
                    continue;
                const RigState& lr = *owned.rig;
                const rig::BoneTransform* frame = nullptr;
                auto socket_frame = [&](rig::AttachPoint pt) -> const rig::BoneTransform* {
                    const std::size_t idx = std::size_t(pt);
                    return (lr.attach_valid & (1u << idx)) ? &lr.attach_frames[idx] : nullptr;
                };
                switch (anchor) {
                case stage_constraints::Anchor::Pelvis:
                    frame = socket_frame(rig::AttachPoint::Pelvis);
                    break;
                case stage_constraints::Anchor::Chest:
                    frame = socket_frame(rig::AttachPoint::Chest);
                    break;
                case stage_constraints::Anchor::Head:
                    frame = socket_frame(rig::AttachPoint::Head);
                    break;
                case stage_constraints::Anchor::HandL:
                    frame = socket_frame(rig::AttachPoint::HandL);
                    break;
                case stage_constraints::Anchor::HandR:
                    frame = socket_frame(rig::AttachPoint::HandR);
                    break;
                case stage_constraints::Anchor::Muzzle:
                    if (lr.muzzle_valid & 1u)
                        frame = &lr.muzzle_frames[0];
                    break;
                case stage_constraints::Anchor::Bone:
                    if (bone_name && bone_name[0]) {
                        const std::size_t n =
                            std::min(lr.world_frames.size(), lr.skeleton.names.size());
                        for (std::size_t bi = 0; bi < n; ++bi) {
                            if (lr.skeleton.names[bi] == bone_name) {
                                frame = &lr.world_frames[bi];
                                break;
                            }
                        }
                    }
                    break;
                default:
                    break;
                }
                if (frame) {
                    for (int axis = 0; axis < 3; ++axis)
                        out_target.position[axis] = frame->position[axis];
                    return true;
                }
                break;
            }
            const float z_off = anchor == stage_constraints::Anchor::Head     ? 64.0f
                              : anchor == stage_constraints::Anchor::Chest    ? 48.0f
                              : anchor == stage_constraints::Anchor::Pelvis   ? 36.0f
                              : anchor == stage_constraints::Anchor::HandL ||
                                        anchor == stage_constraints::Anchor::HandR
                                  ? 44.0f
                                  : 0.0f;
            out_target.position[2] += z_off;
            return true;
        };
        stage_constraints::evaluate(*gStageConstraints, transforms, gAnimTime, anchor_resolver);
        bool any = false;
        for (std::uint32_t index = 0; index < count; ++index) {
            Item& item = config.items[index];
            const auto it = transforms.find(item.uid);
            if (it == transforms.end())
                continue;
            const auto& tf = it->second;
            bool diff = false;
            for (int axis = 0; axis < 3; ++axis) {
                if (std::abs(tf.position[axis] - item.position[axis]) > 1e-4f ||
                    std::abs(tf.angles[axis] - item.angles[axis]) > 1e-4f)
                    diff = true;
            }
            if (!diff)
                continue;
            if (scene_sandbox::apply_drag_override(config, item.uid, tf.position, tf.angles,
                                                   item.scale))
                any = true;
        }
        return any;
    } catch (...) {
        return false;
    }
}

// Unified Kahn topological evaluation order over PropAttach, IK Object space,
// and active DLYCON01 Stage constraints so parent actors always solve before
// dependent children in the exact same frame (zero 1-frame stale lag).
std::size_t build_rig_solve_order(std::size_t (&solve_order)[scene_sandbox::kMaxItems]) noexcept {
    const std::size_t live_n = std::min(gLiveCount, scene_sandbox::kMaxItems);
    std::uint8_t indeg[scene_sandbox::kMaxItems]{};
    bool dep[scene_sandbox::kMaxItems][scene_sandbox::kMaxItems]{};
    auto find_live = [&](std::uint32_t u) -> int {
        if (!u)
            return -1;
        for (std::size_t k = 0; k < live_n; ++k)
            if (gLive[k].state.uid == u)
                return int(k);
        return -1;
    };
    auto add_edge = [&](std::size_t parent_i, std::size_t child_i) {
        if (parent_i == child_i || dep[parent_i][child_i])
            return;
        dep[parent_i][child_i] = true;
        ++indeg[child_i];
    };
    for (std::size_t ci = 0; ci < live_n; ++ci) {
        const std::uint32_t cuid = gLive[ci].state.uid;
        if (!cuid)
            continue;
        rig::Pose keyed;
        const rig::Pose* cp = shown_pose(cuid, keyed);
        if (!cp)
            continue;
        if (cp->attach.active()) {
            const int pi = find_live(cp->attach.parent);
            if (pi >= 0)
                add_edge(std::size_t(pi), ci);
        }
        for (const auto& lt : cp->ik.limbs) {
            if (!lt.enabled)
                continue;
            if (lt.target_space == rig::IkSpace::Object) {
                const int pi = find_live(lt.target_space_uid);
                if (pi >= 0)
                    add_edge(std::size_t(pi), ci);
            }
            if (lt.pole_mode == rig::PoleMode::Position &&
                lt.pole_space == rig::IkSpace::Object) {
                const int pi = find_live(lt.pole_space_uid);
                if (pi >= 0)
                    add_edge(std::size_t(pi), ci);
            }
        }
    }
    if (gStageConstraints) {
        const std::uint32_t cn =
            std::min<std::uint32_t>(gStageConstraints->constraint_count,
                                    std::uint32_t(stage_constraints::kMaxConstraints));
        for (std::uint32_t i = 0; i < cn; ++i) {
            const auto& c = gStageConstraints->constraints[i];
            if (c.muted || !c.slave_uid || !c.target_uid || c.slave_uid == c.target_uid)
                continue;
            const int pi = find_live(c.target_uid);
            const int ci = find_live(c.slave_uid);
            if (pi >= 0 && ci >= 0)
                add_edge(std::size_t(pi), std::size_t(ci));
        }
    }
    bool placed[scene_sandbox::kMaxItems]{};
    std::size_t out_n = 0;
    for (std::size_t step = 0; step < live_n; ++step) {
        std::size_t pick = live_n;
        for (std::size_t k = 0; k < live_n; ++k) {
            if (!placed[k] && indeg[k] == 0) {
                pick = k;
                break;
            }
        }
        if (pick == live_n) {
            for (std::size_t k = 0; k < live_n; ++k) {
                if (!placed[k]) {
                    pick = k;
                    break;
                }
            }
        }
        placed[pick] = true;
        solve_order[out_n++] = pick;
        for (std::size_t ch = 0; ch < live_n; ++ch)
            if (dep[pick][ch] && indeg[ch] > 0)
                --indeg[ch];
    }
    return live_n;
}

bool pose_depends_on_updated_parent(const rig::Pose* pose, const bool (&updated)[scene_sandbox::kMaxItems],
                                    std::size_t live_n) noexcept {
    if (!pose)
        return false;
    auto is_updated = [&](std::uint32_t puid) -> bool {
        if (!puid)
            return false;
        for (std::size_t k = 0; k < live_n; ++k)
            if (updated[k] && gLive[k].state.uid == puid)
                return true;
        return false;
    };
    if (pose->attach.active() && is_updated(pose->attach.parent))
        return true;
    for (const auto& lt : pose->ik.limbs) {
        if (!lt.enabled)
            continue;
        if (lt.target_space == rig::IkSpace::Object && is_updated(lt.target_space_uid))
            return true;
        if (lt.pole_mode == rig::PoleMode::Position &&
            lt.pole_space == rig::IkSpace::Object && is_updated(lt.pole_space_uid))
            return true;
    }
    return false;
}

void animate_clips(const Config& config, const bool* pre_updated = nullptr) noexcept {
    const std::uint32_t tick = gTicks.load(std::memory_order_relaxed);
    const std::uint32_t freeze = gFreezeUid.load(std::memory_order_acquire);
    std::size_t solve_order[scene_sandbox::kMaxItems]{};
    const std::size_t live_n = build_rig_solve_order(solve_order);
    bool updated[scene_sandbox::kMaxItems]{};
    for (std::size_t k = 0; k < live_n; ++k) {
        if (pre_updated && pre_updated[k])
            updated[k] = true;
        else if (gLive[k].rig && gLive[k].rig->solved_tick == tick)
            updated[k] = true;
    }
    for (std::size_t ord = 0; ord < live_n; ++ord) {
        const std::size_t index = solve_order[ord];
        Owned& owned = gLive[index];
        if (!owned.rig || !owned.object)
            continue;
        RigState& state = *owned.rig;
        const std::uint32_t uid = owned.state.uid;
        rig::Pose keyed;
        const rig::Pose* pose = shown_pose(uid, keyed, &state);
        const auto layer_stack = editor_anim_layers_snapshot();
        const auto dense_bundle = editor_dense_anim_snapshot();
        const std::uint32_t layers_seq = layer_stack ? layer_stack->sequence : 0;
        const std::uint32_t dense_seq = dense_bundle ? dense_bundle->sequence : 0;
        const bool timeline =
            (gAnim && (gAnim->has_strips(uid) || gAnim->has_poses(uid))) ||
            (layer_stack && layer_stack->has_layers(uid)) ||
            (dense_bundle && dense_bundle->find(uid) != nullptr);
        const bool timeline_moved =
            (!timeline && state.anim_had_timeline) ||
            (timeline && (state.anim_solved != gAnimTime ||
                          state.anim_solved_revision != gAppliedAnimRevision ||
                          state.anim_solved_layers_seq != layers_seq ||
                          state.anim_solved_dense_seq != dense_seq));
        const bool constraints_arrived = poll_constraints(state);
        const bool arrived = poll_mesh_groups(state) || constraints_arrived;
        const bool parent_dirty = pose_depends_on_updated_parent(pose, updated, live_n);
        const bool wants =
            timeline_moved || (pose && pose->clip.active()) ||
            (gClipPreviewLive.active && gClipPreviewLive.uid == uid) || state.animating ||
            freeze == uid || arrived || parent_dirty || cloth_ticking(state, pose) ||
            gClothResetUid.load(std::memory_order_acquire) == uid || look_moved(state, pose, uid);
        if (!wants || (state.solved_tick == tick && !arrived && !parent_dirty))
            continue;
        const Item* item = config.find(uid);
        if (!item)
            continue;
        if (apply_rig_pose(owned, *item, freeze == uid || arrived || timeline_moved || parent_dirty)) {
            sync_drop_shadow(owned, *item, true);
            updated[index] = true;
        }
    }
}

// The mask the draw loop uses for `object` (the 0x4E6E0 getter).
bool read_mesh_mask(void* object, std::uint64_t& out) noexcept {
    if (!gMeshMaskReady || !object)
        return false;
    __try {
        const auto* bytes = static_cast<const unsigned char*>(object);
        if (const unsigned char small = bytes[kObjectMeshMaskByte]) {
            out = small;
            return true;
        }
        const auto* attributes =
            *reinterpret_cast<const unsigned char* const*>(bytes + kObjectAttributes);
        out = attributes
                  ? *reinterpret_cast<const std::uint64_t*>(attributes + kAttributesMeshMask)
                  : ~0ull;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The CMDL setter's three cases (0x17FD32): every group, a small mask in
// the byte, anything else in the attributes block (created on demand).
bool write_mesh_mask(void* object, std::uint64_t mask) noexcept {
    if (!gMeshMaskReady || !object)
        return false;
    __try {
        auto* bytes = static_cast<unsigned char*>(object);
        auto** attributes = reinterpret_cast<unsigned char**>(bytes + kObjectAttributes);
        if (mask == ~0ull) {
            bytes[kObjectMeshMaskByte] = 0;
            if (*attributes)
                *reinterpret_cast<std::uint64_t*>(*attributes + kAttributesMeshMask) = mask;
            return true;
        }
        if (mask - 1 <= 0xFE) {
            bytes[kObjectMeshMaskByte] = static_cast<unsigned char>(mask);
            return true;
        }
        bytes[kObjectMeshMaskByte] = 0;
        if (!*attributes)
            gMeshMaskAttributes(gScene, object);
        if (!*attributes)
            return false;
        *reinterpret_cast<std::uint64_t*>(*attributes + kAttributesMeshMask) = mask;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void sync_mesh_mask(Owned& owned) noexcept {
    if (!gMeshMaskReady || !owned.object || !owned.rig)
        return;
    RigState& state = *owned.rig;
    const rig::Pose* pose = gAppliedPose ? gAppliedPose->find(owned.state.uid) : nullptr;
    if (pose && pose->mesh.active) {
        if (state.mesh_written && state.mesh_applied == pose->mesh.mask)
            return;
        if (write_mesh_mask(owned.object, pose->mesh.mask)) {
            state.mesh_written = true;
            state.mesh_applied = pose->mesh.mask;
            state.info_at = -1.0;
        }
        return;
    }
    if (!state.mesh_written)
        return;
    const std::uint64_t base =
        rig::spawn_mesh_default(state.mesh_spawn_valid, state.mesh_spawn, state.mesh.get());
    write_mesh_mask(owned.object, base);
    state.mesh_written = false;
    state.info_at = -1.0;
}

// The pose holding the DLYRIG01 attach row of `uid`, or null when the row
// rides on nothing.
const rig::Pose* attached_pose(std::uint32_t uid) noexcept {
    const rig::Pose* pose = gAppliedPose ? gAppliedPose->find(uid) : nullptr;
    return pose && pose->attach.active() && pose->attach.parent != uid ? pose : nullptr;
}

bool write_object_matrix(void* object, const rig::Matrix3x4& matrix) noexcept {
    __try {
        auto* target = static_cast<unsigned char*>(object) + kObjectPropMatrix;
        if (!std::memcmp(target, &matrix, sizeof(matrix)))
            return false;
        std::memcpy(target, &matrix, sizeof(matrix));
        if (gMeshBounds)
            gMeshBounds(object);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool update_barn_light(Owned& owned, const Item& item, void* world) noexcept;
void update_light_object(void* object, const Item& item) noexcept;

void follow_attached(const Config& config) noexcept {
    void* world_ptr = gWorld.load(std::memory_order_acquire);
    std::array<rig::BoneTransform, scene_sandbox::kMaxItems> solved_world{};
    std::array<bool, scene_sandbox::kMaxItems> has_solved{};
    std::array<bool, scene_sandbox::kMaxItems> eff_vis_table{};
    for (std::size_t i = 0; i < gLiveCount; ++i) {
        const Item* it = config.find(gLive[i].state.uid);
        eff_vis_table[i] = !it || it->visible();
    }

    auto resolve_parent_frame = [&](const rig::PropAttach& attach, rig::BoneTransform& frame,
                                    bool& parent_visible) -> bool {
        parent_visible = true;
        std::size_t parent_idx = gLiveCount;
        const Owned* parent = find_owned(attach.parent, &parent_idx);
        const Item* parent_item = config.find(attach.parent);
        if (parent_idx < gLiveCount)
            parent_visible = eff_vis_table[parent_idx];
        else if (parent_item)
            parent_visible = parent_item->visible();
        if (parent && parent->rig &&
            rig::resolve_attach_frame(attach, parent->rig->skeleton.names,
                                      parent->rig->world_frames, parent->rig->attach_frames,
                                      parent->rig->attach_valid, frame)) {
            return true;
        }
        if (parent_idx < gLiveCount && has_solved[parent_idx]) {
            frame = solved_world[parent_idx];
            return true;
        }
        if (parent_item) {
            scene_sandbox::Transform transform{};
            if (scene_sandbox::build_transform(*parent_item, transform)) {
                for (int axis = 0; axis < 3; ++axis)
                    frame.position[axis] = transform.position[axis];
                frame.scale = transform.scale;
                frame.rotation = {transform.quat[0], transform.quat[1], transform.quat[2],
                                  transform.quat[3]};
                return true;
            }
        }
        return false;
    };

    std::uint32_t attached = 0;
    for (int pass = 0; pass < 8; ++pass) {
        bool progressed = false;
        for (std::size_t index = 0; index < gLiveCount; ++index) {
            if (has_solved[index])
                continue;
            Owned& owned = gLive[index];
            if (!owned.object && !owned.barn_count)
                continue;
            const rig::Pose* pose = attached_pose(owned.state.uid);
            if (!pose)
                continue;
            const Item* item = config.find(owned.state.uid);
            if (!item)
                continue;
            const rig::PropAttach& attach = pose->attach;
            if (attach.parent == owned.state.uid)
                continue;
            std::size_t parent_idx = gLiveCount;
            if (find_owned(attach.parent, &parent_idx) && attached_pose(attach.parent) &&
                !has_solved[parent_idx] && pass < 7) {
                continue;
            }
            rig::BoneTransform frame{};
            frame.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
            bool parent_visible = true;
            resolve_parent_frame(attach, frame, parent_visible);
            const bool eff_visible = item->visible() && parent_visible;
            eff_vis_table[index] = eff_visible;
            Item effective = *item;
            if (eff_visible)
                effective.flags |= scene_sandbox::kRowVisible;
            else
                effective.flags &= ~scene_sandbox::kRowVisible;

            rig::BoneTransform world{};
            if (!rig::attached_world(frame, item->position, item->angles, item->scale, world))
                continue;
            solved_world[index] = world;
            has_solved[index] = true;
            progressed = true;
            ++attached;

            const std::int8_t vis_byte = eff_visible ? 1 : 0;
            if (owned.state.is_light || owned.barn_count) {
                double local[7]{item->position[0], item->position[1], item->position[2],
                                item->angles[0],   item->angles[1],   item->angles[2],
                                item->scale};
                double wpose[7]{};
                if (rig::attached_pose_to_world(frame, local, wpose)) {
                    for (int axis = 0; axis < 3; ++axis) {
                        effective.position[axis] = float(wpose[axis]);
                        effective.angles[axis] = float(wpose[axis + 3]);
                    }
                    if (owned.barn_count) {
                        update_barn_light(owned, effective, world_ptr);
                    } else if (owned.object) {
                        update_light_object(owned.object, effective);
                        if (owned.attached_visible != vis_byte) {
                            sync_flags(owned.object, effective);
                            owned.attached_visible = vis_byte;
                        }
                    }
                }
            } else if (owned.object) {
                if (owned.attached_visible != vis_byte) {
                    sync_flags(owned.object, effective);
                    owned.attached_visible = vis_byte;
                }
                if (write_object_matrix(owned.object, rig::to_matrix(world)))
                    sync_drop_shadow(owned, effective, owned.rig != nullptr);
            }
        }
        if (!progressed)
            break;
    }
    gAttachedProps.store(attached, std::memory_order_relaxed);
}

std::atomic<std::uint32_t> gOnionTarget{0};
std::mutex gOnionMutex;
std::shared_ptr<const OnionSkinSnapshot> gOnion;
struct OnionCache {
    std::uint32_t uid = 0;
    const anim::Timeline* timeline = nullptr;
    std::uint32_t timeline_sequence = 0;
    std::uint32_t scene_sequence = 0;
    const RigState* rig = nullptr;
    std::uint32_t pose_revision = 0;
    blocking::GhostTarget previous, next;
    bool published = false;
} gOnionCache;

void publish_onion(std::shared_ptr<const OnionSkinSnapshot> snapshot) noexcept {
    std::lock_guard<std::mutex> lock(gOnionMutex);
    gOnion = std::move(snapshot);
}

bool ghost_clip_base(const RigState& state, const Item& item, bool idle, double time,
                     rig::Skeleton& out, std::vector<rig::Attachment>& attach, bool& settled) {
    if (!gAnim || !gAnim->has_strips(item.uid) || !state.shape ||
        state.clip_pose.size() != state.skeleton.size())
        return false;
    anim::ClipLayer layers[anim::kMaxActiveClips];
    const std::size_t count =
        anim::clip_layers(*gAnim, item.uid, time, layers, anim::kMaxActiveClips);
    if (!count)
        return false;
    std::shared_ptr<const clip_service::Prepared> prepared[anim::kMaxActiveClips];
    bool ready[anim::kMaxActiveClips]{};
    std::size_t ready_count = 0;
    std::size_t dominant = 0;
    float dominant_weight = -1.0f;
    for (std::size_t i = 0; i < count; ++i) {
        const auto loaded =
            clip_service::prepared(state.shape, layers[i].strip->clip_id, prepared[i]);
        if (loaded == clip_service::State::Loading)
            settled = false;
        ready[i] = loaded == clip_service::State::Ready && prepared[i] && prepared[i]->clip;
        if (ready[i]) {
            ++ready_count;
            const float score = layers[i].weight * layers[i].strip->weight;
            if (score >= dominant_weight) {
                dominant_weight = score;
                dominant = i;
            }
        }
    }
    if (!ready_count)
        return false;
    const rig::Skeleton& base = idle ? state.idle : state.skeleton;
    out = state.clip_pose;
    RigState& scratch = const_cast<RigState&>(state);
    if (!evaluate_clip_stack(scratch, layers, prepared, ready, count, base,
                             out.bind_local.data(), settled))
        return false;
    attach = prepared[dominant]->attach;
    return true;
}

bool solve_ghost(const RigState& state, const Item& item, double time, const anim::PoseKey* key,
                 std::vector<float>& origins, bool& settled) {
    Item placed = item;
    anim::MoveSample sample;
    if (gAnim && anim::evaluate_move(*gAnim, item.uid, time, sample)) {
        for (int axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(sample.position[axis]) || !std::isfinite(sample.angles[axis]))
                return false;
            placed.position[axis] = std::clamp(sample.position[axis], -scene_sandbox::kPositionLimit,
                                               scene_sandbox::kPositionLimit);
            placed.angles[axis] = std::clamp(sample.angles[axis], -scene_sandbox::kAngleLimit,
                                             scene_sandbox::kAngleLimit);
        }
        if (std::isfinite(sample.scale) && sample.scale > 0.0f)
            placed.scale =
                std::clamp(sample.scale, scene_sandbox::kScaleMin, scene_sandbox::kScaleMax);
    }
    scene_sandbox::Transform transform{};
    if (!scene_sandbox::build_transform(placed, transform))
        return false;
    rig::BoneTransform root{};
    for (int axis = 0; axis < 3; ++axis)
        root.position[axis] = transform.position[axis];
    root.scale = transform.scale;
    root.rotation = rig::quat_normalize(
        {transform.quat[0], transform.quat[1], transform.quat[2], transform.quat[3]});
    const rig::Pose* published = gAppliedPose ? gAppliedPose->find(item.uid) : nullptr;
    if (rig::shows_bind(published))
        return false;
    rig::Pose pose = *published;
    const auto dense_bundle = editor_dense_anim_snapshot();
    const auto layer_stack = editor_anim_layers_snapshot();
    if (!key && dense_bundle) {
        if (const auto* ds = dense_bundle->find(item.uid))
            dense_anim::sample_pose(*ds, time, pose);
    }
    rig::Pose sampled;
    const rig::Pose* layers = key ? &key->pose : nullptr;
    if (!layers && gAnim && gAnim->has_poses(item.uid) &&
        anim::evaluate_pose(*gAnim, item.uid, time, sampled))
        layers = &sampled;
    if (layers) {
        pose.controls = layers->controls;
        if (!key && dense_bundle && dense_bundle->find(item.uid)) {
            for (const auto& ov : layers->bones)
                pose.set_bone(ov.key, ov.angles);
        } else {
            pose.bones = layers->bones;
        }
        pose.details = layers->details;
        pose.ik = layers->ik;
        pose.root_pos = layers->root_pos;
        pose.root_rot = layers->root_rot;
    }
    if (!key && layer_stack && layer_stack->has_layers(item.uid))
        pose = anim_layers::evaluate_stack(*layer_stack, item.uid, time, pose, &state.skeleton,
                                           &state.classes);
    const bool dense_active = !key && dense_bundle && dense_bundle->find(item.uid) != nullptr;
    const bool idle = !dense_active && pose.preset == rig::Preset::Idle && state.has_idle();
    rig::Skeleton clip_base;
    std::vector<rig::Attachment> clip_attach;
    const bool clipped =
        ghost_clip_base(state, item, idle, time, clip_base, clip_attach, settled);
    const rig::Skeleton& base = clipped ? clip_base : idle ? state.idle : state.skeleton;
    auto deltas = pose.edited() ? rig::character_deltas(base, state.map, nullptr, pose, nullptr,
                                                        clipped ? &state.skeleton : nullptr)
                                : std::vector<rig::Quat>{};
    static const std::vector<rig::Attachment> kNone;
    const auto& attach = clipped ? clip_attach : idle ? state.attach : kNone;
    const rig::Skeleton* posed_on = &base;
    rig::Skeleton lifted;
    if (state.ik.fits(base) && pose.ik.active() &&
        rig::apply_limb_ik(base, attach, state.ik, pose.ik, deltas, lifted, nullptr))
        posed_on = &lifted;
    std::vector<rig::BoneTransform> model;
    if (!rig::solve_model(*posed_on, deltas, attach, model))
        return false;
    root = rig::posed_root(root, &pose);
    origins.resize(model.size() * 3);
    for (std::size_t bone = 0; bone < model.size(); ++bone) {
        const rig::BoneTransform frame = rig::concat(root, model[bone]);
        for (int axis = 0; axis < 3; ++axis)
            origins[bone * 3 + std::size_t(axis)] = frame.position[axis];
    }
    return true;
}

void update_onion_skin(const Config& config) noexcept {
    const std::uint32_t uid = gOnionTarget.load(std::memory_order_acquire);
    const Owned* owned = nullptr;
    const Item* item = uid ? config.find(uid) : nullptr;
    for (std::size_t index = 0; item && index < gLiveCount; ++index)
        if (gLive[index].state.uid == uid && gLive[index].object && gLive[index].rig)
            owned = &gLive[index];
    blocking::GhostTarget previous, next;
    const bool bind = rig::shows_bind(gAppliedPose ? gAppliedPose->find(uid) : nullptr);
    if (owned && !bind && gAnim && blocking::ghost_track(*gAnim, uid))
        blocking::ghost_targets(*gAnim, uid, gAnimTime, previous, next);
    if (!owned || (!previous.valid() && !next.valid())) {
        if (gOnionCache.published) {
            publish_onion(nullptr);
            gOnionCache = OnionCache{};
        }
        return;
    }
    const OnionCache want{uid,
                          gAnim.get(),
                          gAnim->sequence,
                          config.sequence,
                          owned->rig.get(),
                          gAppliedPoseRevision,
                          previous,
                          next,
                          true};
    if (gOnionCache.published && want.uid == gOnionCache.uid &&
        want.timeline == gOnionCache.timeline &&
        want.timeline_sequence == gOnionCache.timeline_sequence &&
        want.scene_sequence == gOnionCache.scene_sequence && want.rig == gOnionCache.rig &&
        want.pose_revision == gOnionCache.pose_revision &&
        want.previous.same(gOnionCache.previous) && want.next.same(gOnionCache.next))
        return;
    try {
        auto snapshot = std::make_shared<OnionSkinSnapshot>();
        snapshot->uid = uid;
        snapshot->links = blocking::ghost_links(owned->rig->skeleton.parents, owned->rig->classes);
        bool settled = true;
        auto fill = [&](const blocking::GhostTarget& target, OnionGhost& ghost) {
            if (!target.valid())
                return;
            const anim::PoseKey* key = target.source == blocking::GhostSource::Pose
                                           ? &gAnim->poses[std::size_t(target.key)]
                                           : nullptr;
            ghost.source = std::uint8_t(target.source);
            ghost.key = target.key >= 0 ? std::uint32_t(target.key) : 0u;
            ghost.time = float(target.time);
            ghost.valid =
                solve_ghost(*owned->rig, *item, target.time, key, ghost.origins, settled);
        };
        fill(previous, snapshot->previous);
        fill(next, snapshot->next);
        publish_onion(std::move(snapshot));
        gOnionCache = settled ? want : OnionCache{};
        gOnionCache.published = true;
    } catch (...) {
        publish_onion(nullptr);
        gOnionCache = OnionCache{};
    }
}

void sync_appearance(const Config& config) noexcept {
    for (std::size_t index = 0; index < gLiveCount; ++index)
        sync_mesh_mask(gLive[index]);
    follow_attached(config);
    update_onion_skin(config);
}

void count_rigs() noexcept {
    std::uint32_t rigs = 0;
    for (std::size_t index = 0; index < gLiveCount; ++index)
        if (gLive[index].object && gLive[index].rig)
            ++rigs;
    gRiggedCount.store(rigs, std::memory_order_relaxed);
}

void* model_data(void* handle) noexcept {
    __try {
        return handle ? *reinterpret_cast<void**>(handle) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void* create_mesh(void* model, const scene_sandbox::Transform& transform, const char* desc,
                  const Item& item, void* world) noexcept {
    __try {
        return gCreateMesh(gMesh, model, &transform, desc, scene_sandbox::kPropObjectFlags,
                           scene_sandbox::prop_type_flags(item.cast_shadows()), world);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void create_prop(const Item& item, void* model, const scene_sandbox::Transform& transform,
                 void* world) noexcept {
    // A rig row whose model carries a posable character skeleton becomes a
    // CSceneAnimatableObject; anything else stays the reviewed static
    // CSceneObject path.
    std::shared_ptr<RigState> rig_state;
    if (item.rig())
        rig_state = load_rig(model_data(model), item.wire_model);
    if (rig_state) {
        if (const rig::PresetEntry* preset = rig::find_idle_preset(item.wire_model)) {
            try {
                if (rig::apply_preset(rig_state->skeleton, rig::preset_bones(*preset),
                                      preset->count, rig_state->idle))
                    rig_state->attach = rig::resolve_attachments(
                        rig_state->idle, rig::preset_attachments(*preset), preset->attach_count);
            } catch (...) {
                rig_state->idle = {};
                rig_state->attach.clear();
            }
        }
        try {
            auto shape = std::make_shared<clip_service::Shape>();
            shape->model = item.wire_model;
            for (char& c : shape->model)
                c = c == '\\' ? '/' : char(std::tolower(static_cast<unsigned char>(c)));
            if (shape->model.rfind("models/dolly_stock/", 0) == 0)
                shape->model.erase(7, 12);
            if (shape->model.size() > 2 &&
                shape->model.compare(shape->model.size() - 2, 2, "_c") == 0)
                shape->model.resize(shape->model.size() - 2);
            shape->bind = std::make_shared<const rig::Skeleton>(rig_state->skeleton);
            if (rig_state->has_idle())
                shape->idle = std::make_shared<const rig::Skeleton>(rig_state->idle);
            shape->attach = rig_state->attach;
            rig_state->clip_pose = rig_state->skeleton;
            rig_state->shape = std::move(shape);
        } catch (...) {
            rig_state->shape.reset();
            rig_state->clip_pose = rig::Skeleton{};
        }
        build_cloth(*rig_state);
        if (rig_state->shape && constraints_enabled()) {
            rig_state->constraints_pending = true;
            poll_constraints(*rig_state);
        }
        if (rig_state->shape) {
            rig_state->mesh_pending = true;
            poll_mesh_groups(*rig_state);
        }
    }
    void* object = nullptr;
    if (rig_state) {
        object = create_mesh(model, transform, kAnimatableDesc, item, world);
        unsigned char* data = nullptr;
        if (object && !palette(object, rig_state->skeleton.size(), data)) {
            // meshsystem fell back to its base desc (0x28396) or sized a
            // different palette: keep the object as a static prop rather
            // than writing into an unknown layout.
            rig_state.reset();
        }
    }
    if (!object)
        object = create_mesh(model, transform, nullptr, item, world);
    if (!object) {
        add_owned(nullptr, item, LiveState::Failed);
        set_error(Error::CreateFailed, "MeshSystem001 refused a static prop.");
        return;
    }
    sync_flags(object, item);
    if (rig_state)
        rig_state->mesh_spawn_valid = read_mesh_mask(object, rig_state->mesh_spawn);
    // The object must hold one flex value per model controller before any
    // morph write; otherwise the morphs stay off and the jaw bone opens.
    if (rig_state && rig_state->morph_rig.usable()) {
        float* flex = nullptr;
        if (!flex_values(object, rig_state->morph_rig.controllers.size(), flex))
            drop_morphs(*rig_state);
    }
    add_owned(object, item, LiveState::Spawned, &rig_state);
    if (Owned* owned = find_owned(item.uid)) {
        if (rig_state)
            apply_rig_pose(*owned, item);
        sync_drop_shadow(*owned, item);
    }
}

void* create_barn_object(const unsigned char* desc, void* world) noexcept {
    __try {
        void* object = gCreateBarn(gScene, desc, world);
        if (object && *reinterpret_cast<std::uintptr_t*>(object) != gSceneBase + kSceneBarnVtable) {
            gDeleteObject(gScene, object);
            return nullptr;
        }
        return object;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// Mirror of the client's per-object barn update (client 0x139D7A3..0x139E14E):
// desc rewrite bracketed by obj+0x270, the unscaled world matrix at obj+0x30,
// the bounds refresh (also the fix for the post-create hotspot), the owner
// handle, the castshadows/count attributes and the barn type flags.
bool configure_barn_object(void* object, const scene_sandbox::BarnLight& light,
                           std::uint32_t face, std::uint32_t owner, bool fresh) noexcept {
    __try {
        auto* bytes = static_cast<unsigned char*>(object);
        const unsigned char* desc = light.descs[face].data();
        bool refresh = fresh;
        if (!fresh && std::memcmp(bytes + kObjectBarnDesc, desc, scene_sandbox::kBarnDescBytes)) {
            bytes[kObjectBarnWriting] = 1;
            scene_sandbox::copy_barn_desc(bytes + kObjectBarnDesc, desc);
            bytes[kObjectBarnWriting] = 0;
            refresh = true;
        }
        if (fresh || std::memcmp(bytes + kObjectPropMatrix, light.matrix, sizeof(light.matrix))) {
            std::memcpy(bytes + kObjectPropMatrix, light.matrix, sizeof(light.matrix));
            refresh = true;
        }
        if (refresh) {
            gObjectBounds(object);
            const auto* attributes = *reinterpret_cast<unsigned char* const*>(bytes + kObjectAttributes);
            if (attributes &&
                *reinterpret_cast<const std::int32_t*>(attributes + kAttributesPendingSync))
                gAttributeSync(gScene, object);
        }
        *reinterpret_cast<std::uint32_t*>(bytes + kObjectOwner) = owner;
        gAttributes(gScene, object);
        auto* attributes = *reinterpret_cast<unsigned char**>(bytes + kObjectAttributes);
        if (!attributes)
            return false;
        auto* table = attributes + scene_sandbox::kBarnAttributeIntTable;
        if (!scene_sandbox::set_inline_int_attribute(table, scene_sandbox::kBarnAttrCastShadows,
                                                     light.cast_shadows ? 1 : 0) ||
            !scene_sandbox::set_inline_int_attribute(table, scene_sandbox::kBarnAttrFrustumCount,
                                                     std::int32_t(light.count)))
            return false;
        auto* type_flags = reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags);
        const std::uint64_t next =
            scene_sandbox::barn_type_flags(*type_flags, light.volumetric_fog);
        if (next != *type_flags) {
            *type_flags = next;
            gSyncFlags(gScene, object);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool spawn_barn_frusta(Owned& owned, const scene_sandbox::BarnLight& light, const Item& item,
                       void* world) noexcept {
    const auto owner =
        scene_sandbox::owner_handle(item, gPlayerHandle.load(std::memory_order_relaxed));
    owned.barn = {};
    owned.barn_count = 0;
    owned.object = nullptr;
    for (std::uint32_t face = 0; face < light.count; ++face) {
        void* object = create_barn_object(light.descs[face].data(), world);
        if (!object) {
            delete_engine_objects(owned);
            return false;
        }
        owned.barn[face] = object;
        owned.barn_count = face + 1;
        if (!configure_barn_object(object, light, face, owner, true)) {
            delete_engine_objects(owned);
            return false;
        }
    }
    owned.object = owned.barn[0];
    gLastOwnerHandle.store(owner, std::memory_order_relaxed);
    return true;
}

void create_barn_light(const Item& item, void* world) noexcept {
    scene_sandbox::BarnLight light{};
    if (!scene_sandbox::build_barn_light(item, light)) {
        add_owned(nullptr, item, LiveState::Failed);
        return;
    }
    Owned staged{};
    if (!spawn_barn_frusta(staged, light, item, world)) {
        add_owned(nullptr, item, LiveState::Failed);
        set_error(Error::CreateFailed, "SceneSystem_002 refused a barn light object.");
        return;
    }
    add_owned(staged.object, item, LiveState::Spawned);
    if (Owned* owned = find_owned(item.uid)) {
        owned->barn = staged.barn;
        owned->barn_count = staged.barn_count;
    } else {
        delete_engine_objects(staged);
    }
}

bool update_barn_light(Owned& owned, const Item& item, void* world) noexcept {
    scene_sandbox::BarnLight light{};
    if (!scene_sandbox::build_barn_light(item, light))
        return false;
    if (light.count != owned.barn_count) {
        delete_engine_objects(owned);
        if (!world_alive(world) || !spawn_barn_frusta(owned, light, item, world)) {
            owned.state.state = LiveState::Failed;
            set_error(Error::CreateFailed, "SceneSystem_002 refused a barn light object.");
        }
        return true;
    }
    const auto owner =
        scene_sandbox::owner_handle(item, gPlayerHandle.load(std::memory_order_relaxed));
    for (std::uint32_t face = 0; face < owned.barn_count; ++face)
        configure_barn_object(owned.barn[face], light, face, owner, false);
    gLastOwnerHandle.store(owner, std::memory_order_relaxed);
    return false;
}

void create_item(const Item& item, void* world) noexcept {
    // Before any engine call, prove the world is still registered and carries
    // the reviewed CSceneWorld vtable.
    if (!world_alive(world))
        return;
    if (!item.is_light) {
        if (!item.has_model())
            return;
        const LoadSlot* slot = find_slot(item.model);
        const auto state = slot ? LoadState(slot->state.load(std::memory_order_acquire))
                                : LoadState::Empty;
        if (state == LoadState::Empty) {
            request_model(item.model);
            return;
        }
        if (state == LoadState::Pending)
            return;
        if (state == LoadState::Failed) {
            if (slot && !slot->error_fallback &&
                GetTickCount64() - slot->failed_ms >= kFailedRetryCooldownMs) {
                request_model(item.model);
                return;
            }
            add_owned(nullptr, item, LiveState::Failed);
            return;
        }
        void* model = slot->handle.load(std::memory_order_acquire);
        scene_sandbox::Transform transform{};
        if (!model || !scene_sandbox::build_transform(item, transform)) {
            add_owned(nullptr, item, LiveState::Failed);
            return;
        }
        create_prop(item, model, transform, world);
        return;
    }
    if (gBarnReady && scene_sandbox::uses_barn_light(item.light_type)) {
        create_barn_light(item, world);
        return;
    }
    alignas(16) unsigned char desc[scene_sandbox::kLightDescBytes]{};
    if (!scene_sandbox::build_light_desc(item, desc)) {
        add_owned(nullptr, item, LiveState::Failed);
        return;
    }
    normalize_desc(desc);
    void* object = nullptr;
    __try {
        object = gCreateLight(gScene, desc, world);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        object = nullptr;
    }
    if (!object) {
        add_owned(nullptr, item, LiveState::Failed);
        set_error(Error::CreateFailed, "SceneSystem_002 refused a light object.");
        return;
    }
    sync_flags(object, item);
    add_owned(object, item, LiveState::Spawned);
}

void update_transform(void* object, const Item& item) noexcept {
    if (!object || item.is_light)
        return;
    scene_sandbox::Transform transform{};
    if (!scene_sandbox::build_transform(item, transform))
        return;
    __try {
        unsigned char* bytes = static_cast<unsigned char*>(object);
        if (!scene_sandbox::write_matrix3x4(transform, bytes + kObjectPropMatrix))
            return;
        if (gMeshBounds)
            gMeshBounds(object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void update_light_object(void* object, const Item& item) noexcept {
    alignas(16) unsigned char desc[scene_sandbox::kLightDescBytes]{};
    if (!object || !scene_sandbox::build_light_desc(item, desc))
        return;
    normalize_desc(desc);
    __try {
        auto* bytes = static_cast<unsigned char*>(object);
        std::memcpy(bytes + kObjectLightDesc, desc, sizeof(desc));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    write_owner(object, item);
    apply_visibility(object, item);
    __try {
        auto* bytes = static_cast<unsigned char*>(object);
        if (gLightBounds)
            gLightBounds(object, bytes + kObjectLightPositionA,
                         bytes + kObjectLightPositionB);
        if (gSyncFlags)
            gSyncFlags(gScene, object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool update_light(Owned& owned, const Item& item, void* world) noexcept {
    if (owned.barn_count)
        return update_barn_light(owned, item, world);
    update_light_object(owned.object, item);
    return false;
}

bool respawn_light(Owned& owned, const Item& item, void* world) noexcept {
    if (!world_alive(world) || !item.is_light || owned.state.state != LiveState::Spawned)
        return false;
    if (owned.barn_count || (gBarnReady && scene_sandbox::uses_barn_light(item.light_type))) {
        scene_sandbox::BarnLight light{};
        if (!scene_sandbox::build_barn_light(item, light))
            return false;
        delete_engine_objects(owned);
        if (!world_alive(world) || !spawn_barn_frusta(owned, light, item, world)) {
            owned.state.state = LiveState::Failed;
            set_error(Error::CreateFailed, "SceneSystem_002 refused a barn light object.");
            return false;
        }
        return true;
    }
    alignas(16) unsigned char desc[scene_sandbox::kLightDescBytes]{};
    if (!scene_sandbox::build_light_desc(item, desc))
        return false;
    normalize_desc(desc);
    delete_engine_objects(owned);
    if (!world_alive(world)) {
        owned.state.state = LiveState::Failed;
        return false;
    }
    void* object = nullptr;
    __try {
        object = gCreateLight(gScene, desc, world);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        object = nullptr;
    }
    if (!object) {
        owned.state.state = LiveState::Failed;
        set_error(Error::CreateFailed, "SceneSystem_002 refused a light object.");
        return false;
    }
    sync_flags(object, item);
    owned.object = object;
    owned.state.state = LiveState::Spawned;
    return true;
}

void recount_live_counts(const Config& desired) noexcept {
    std::uint32_t props = 0, lights = 0, failed = 0;
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        if (gLive[index].state.state == LiveState::Failed) {
            ++failed;
        } else if (gLive[index].object) {
            if (gLive[index].state.is_light)
                ++lights;
            else
                ++props;
        }
    }
    std::uint32_t spawnable = 0;
    for (std::uint32_t index = 0; index < desired.count; ++index)
        if (scene_sandbox::spawnable(desired.items[index]))
            ++spawnable;
    count_rigs();
    count_drop_shadows();
    gSpawnedProps.store(props, std::memory_order_relaxed);
    gSpawnedLights.store(lights, std::memory_order_relaxed);
    gPendingItems.store(spawnable > props + lights + failed
                            ? spawnable - props - lights - failed
                            : 0,
                        std::memory_order_relaxed);
    gRejectedRows.store(desired.rejected, std::memory_order_relaxed);
}

void flush_shadow_refreshes(const Config& current, void* world, const DragOverride& drag,
                            bool suppress_playback) noexcept {
    if (!world_alive(world))
        return;
    bool any_pending = false;
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        if (gLive[index].shadow_refresh.pending) {
            any_pending = true;
            break;
        }
    }
    if (!any_pending)
        return;
    const double now = wall_seconds();
    bool refreshed = false;
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        Owned& owned = gLive[index];
        if (!owned.shadow_refresh.pending)
            continue;
        const Item* item = current.find(owned.state.uid);
        if (!item || owned.state.state != LiveState::Spawned || !owned.object ||
            !scene_sandbox::light_needs_shadow_refresh(*item) || attached_pose(item->uid)) {
            scene_sandbox::clear_shadow_refresh(owned.shadow_refresh);
            continue;
        }
        const bool dragging = drag.active && drag.uid == owned.state.uid;
        if (scene_sandbox::advance_shadow_refresh(owned.shadow_refresh, now, dragging,
                                                  suppress_playback)) {
            respawn_light(owned, *item, world);
            scene_sandbox::clear_shadow_refresh(owned.shadow_refresh);
            refreshed = true;
        }
    }
    if (refreshed)
        recount_live_counts(current);
}

void apply_plan(const Plan& plan, const Config& desired, void* world) noexcept {
    if (!world_alive(world)) {
        drop_all(true);
        return;
    }
    if (plan.world_reset)
        drop_all(true);
    for (std::size_t index = 0; index < plan.delete_count; ++index) {
        std::size_t position = 0;
        if (!find_owned(plan.deletes[index], &position))
            continue;
        delete_engine_objects(gLive[position]);
        remove_owned(position);
    }
    for (std::size_t index = 0; index < plan.create_count; ++index) {
        const Item* item = desired.find(plan.creates[index]);
        if (item)
            create_item(*item, world);
    }
    for (std::size_t index = 0; index < plan.transform_count; ++index) {
        Owned* owned = find_owned(plan.transforms[index]);
        const Item* item = desired.find(plan.transforms[index]);
        if (owned && item) {
            // An attached prop's row holds its offset on the bone; the
            // follow pass writes its world matrix.
            if (!attached_pose(item->uid))
                update_transform(owned->object, *item);
            if (owned->rig)
                apply_rig_pose(*owned, *item);
            sync_drop_shadow(*owned, *item);
            for (int axis = 0; axis < 3; ++axis) {
                owned->state.position[axis] = item->position[axis];
                owned->state.angles[axis] = item->angles[axis];
            }
            owned->state.scale = item->scale;
        }
    }
    for (std::size_t index = 0; index < plan.light_count; ++index) {
        Owned* owned = find_owned(plan.lights[index]);
        const Item* item = desired.find(plan.lights[index]);
        if (owned && item) {
            const bool geom_changed =
                scene_sandbox::light_shadow_geometry_changed(owned->state, *item);
            const bool recreated = update_light(*owned, *item, world);
            if (recreated || !scene_sandbox::light_needs_shadow_refresh(*item) ||
                attached_pose(item->uid)) {
                scene_sandbox::clear_shadow_refresh(owned->shadow_refresh);
            } else if (geom_changed) {
                scene_sandbox::arm_shadow_refresh(owned->shadow_refresh, wall_seconds());
            }
            owned->state.light_type = item->light_type;
            owned->state.flags = item->flags;
            owned->state.scale = item->scale;
            for (int axis = 0; axis < 3; ++axis) {
                owned->state.position[axis] = item->position[axis];
                owned->state.angles[axis] = item->angles[axis];
                owned->state.color[axis] = item->color[axis];
            }
            owned->state.intensity = item->intensity;
            owned->state.radius = item->radius;
            owned->state.inner_cone = item->inner_cone;
            owned->state.outer_cone = item->outer_cone;
            owned->state.softness = item->softness;
            owned->state.soft_y = item->soft_y;
            owned->state.luminaire_scale = item->luminaire_scale;
        }
    }
    for (std::size_t index = 0; index < plan.flags_count; ++index) {
        Owned* owned = find_owned(plan.flags[index]);
        const Item* item = desired.find(plan.flags[index]);
        if (owned && item && owned->object) {
            // A light's visibility and shadow flags live in its desc (color,
            // +0x3D): rewrite the whole desc so a hide really silences it.
            if (item->is_light) {
                const bool geom_changed =
                    scene_sandbox::light_shadow_geometry_changed(owned->state, *item);
                const bool recreated = update_light(*owned, *item, world);
                if (recreated || !scene_sandbox::light_needs_shadow_refresh(*item) ||
                    attached_pose(item->uid)) {
                    scene_sandbox::clear_shadow_refresh(owned->shadow_refresh);
                } else if (geom_changed) {
                    scene_sandbox::arm_shadow_refresh(owned->shadow_refresh, wall_seconds());
                }
            } else {
                sync_flags(owned->object, *item);
                sync_drop_shadow(*owned, *item);
            }
            owned->state.flags = item->flags;
        }
    }
    recount_live_counts(desired);
}

Item drag_preview_item(const DragPreviewRequest& request) noexcept {
    Item item{};
    item.flags = scene_sandbox::kRowVisible;
    item.library_index = scene_sandbox::kStockPropIndex;
    for (int axis = 0; axis < 3; ++axis) {
        item.position[axis] = request.position[axis];
        item.angles[axis] = request.angles[axis];
    }
    item.scale = request.scale;
    std::memcpy(item.model, request.model, sizeof(item.model));
    std::memcpy(item.wire_model, request.wire, sizeof(item.wire_model));
    return item;
}

void pose_drag_preview(const scene_sandbox::Transform& transform) noexcept {
    DragPreviewLive& preview = gDragPreview;
    if (!preview.posed || !preview.object ||
        preview.matrices.size() != preview.model_space.size())
        return;
    rig::BoneTransform root{};
    for (int axis = 0; axis < 3; ++axis)
        root.position[axis] = transform.position[axis];
    root.scale = transform.scale;
    root.rotation = rig::quat_normalize(
        {transform.quat[0], transform.quat[1], transform.quat[2], transform.quat[3]});
    for (std::size_t bone = 0; bone < preview.model_space.size(); ++bone)
        preview.matrices[bone] = rig::to_matrix(rig::concat(root, preview.model_space[bone]));
    unsigned char* data = nullptr;
    if (!palette(preview.object, preview.matrices.size(), data) ||
        !write_palette(data, preview.matrices.data(), preview.matrices.size())) {
        preview.posed = false;
        gPreviewPosed.store(0, std::memory_order_relaxed);
        return;
    }
    refresh_bounds(preview.object);
    rig::Bounds mesh{}, posed{};
    if (read_bounds(preview.object, mesh) && mesh.valid() &&
        rig::posed_bounds(preview.matrices.data(), preview.matrices.size(),
                          rig::kPoseBoundsPadding, transform.scale, &mesh, posed) &&
        !rig::contains(mesh, posed))
        push_bounds(preview.object, posed);
}

std::vector<rig::BoneTransform> drag_preview_pose(void* model, const char* wire) noexcept {
    std::vector<rig::BoneTransform> posed;
    std::shared_ptr<RigState> rig_state = load_rig(model_data(model), wire);
    if (!rig_state)
        return posed;
    try {
        const rig::Skeleton* base = &rig_state->skeleton;
        std::vector<rig::Attachment> attach;
        if (const rig::PresetEntry* preset = rig::find_idle_preset(wire)) {
            if (rig::apply_preset(rig_state->skeleton, rig::preset_bones(*preset), preset->count,
                                  rig_state->idle)) {
                attach = rig::resolve_attachments(
                    rig_state->idle, rig::preset_attachments(*preset), preset->attach_count);
                base = &rig_state->idle;
            }
        }
        if (!rig::solve_model(*base, std::vector<rig::Quat>{}, attach, posed) ||
            posed.size() != rig_state->skeleton.size())
            posed.clear();
    } catch (...) {
        posed.clear();
    }
    return posed;
}

void spawn_drag_preview(const DragPreviewRequest& request, void* world) noexcept {
    DragPreviewLive& preview = gDragPreview;
    const Item item = drag_preview_item(request);
    const LoadSlot* slot = find_slot(item.model);
    const auto state =
        slot ? LoadState(slot->state.load(std::memory_order_acquire)) : LoadState::Empty;
    if (state == LoadState::Empty) {
        request_model(item.model);
        return;
    }
    if (state == LoadState::Pending)
        return;
    void* model = state == LoadState::Ready ? slot->handle.load(std::memory_order_acquire)
                                            : nullptr;
    scene_sandbox::Transform transform{};
    if (!model || !scene_sandbox::build_transform(item, transform)) {
        preview.failed = true;
        return;
    }
    std::vector<rig::BoneTransform> posed;
    if (request.character)
        posed = drag_preview_pose(model, item.wire_model);
    void* object = nullptr;
    if (!posed.empty()) {
        object = create_mesh(model, transform, kAnimatableDesc, item, world);
        unsigned char* data = nullptr;
        if (object && !palette(object, posed.size(), data))
            posed.clear();
    }
    if (!object)
        object = create_mesh(model, transform, nullptr, item, world);
    if (!object) {
        preview.failed = true;
        return;
    }
    sync_flags(object, item);
    preview.object = object;
    preview.world = world;
    for (int axis = 0; axis < 3; ++axis) {
        preview.position[axis] = request.position[axis];
        preview.angles[axis] = request.angles[axis];
    }
    preview.scale = request.scale;
    preview.posed = !posed.empty();
    if (preview.posed) {
        try {
            preview.matrices.resize(posed.size());
            preview.model_space = std::move(posed);
        } catch (...) {
            preview.posed = false;
        }
    }
    pose_drag_preview(transform);
    gPreviewShown.store(1, std::memory_order_relaxed);
    gPreviewPosed.store(preview.posed ? 1u : 0u, std::memory_order_relaxed);
}

std::uint32_t drag_preview_max_existing_uid() noexcept {
    const DragPreviewLive& preview = gDragPreview;
    std::uint32_t highest = 0;
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        const Owned& owned = gLive[index];
        if (!owned.object || owned.state.is_light ||
            std::strncmp(owned.state.model, preview.model, sizeof(preview.model)) != 0)
            continue;
        float distance = 0.0f;
        for (int axis = 0; axis < 3; ++axis) {
            const float delta = owned.state.position[axis] - preview.position[axis];
            distance += delta * delta;
        }
        if (distance <= kPreviewHandoffReach * kPreviewHandoffReach)
            highest = std::max(highest, owned.state.uid);
    }
    return highest;
}

bool drag_preview_handed_off() noexcept {
    const DragPreviewLive& preview = gDragPreview;
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        const Owned& owned = gLive[index];
        if (!owned.object || owned.state.is_light ||
            owned.state.uid <= preview.hold_baseline_uid ||
            std::strncmp(owned.state.model, preview.model, sizeof(preview.model)) != 0)
            continue;
        float distance = 0.0f;
        for (int axis = 0; axis < 3; ++axis) {
            const float delta = owned.state.position[axis] - preview.position[axis];
            distance += delta * delta;
        }
        if (distance <= kPreviewHandoffReach * kPreviewHandoffReach)
            return true;
    }
    return false;
}

void follow_drag_preview(const DragPreviewRequest& request) noexcept {
    DragPreviewLive& preview = gDragPreview;
    if (!preview.object)
        return;
    bool moved = preview.scale != request.scale;
    for (int axis = 0; axis < 3; ++axis)
        moved = moved || preview.position[axis] != request.position[axis] ||
                preview.angles[axis] != request.angles[axis];
    if (!moved)
        return;
    const Item item = drag_preview_item(request);
    scene_sandbox::Transform transform{};
    if (!scene_sandbox::build_transform(item, transform))
        return;
    update_transform(preview.object, item);
    pose_drag_preview(transform);
    for (int axis = 0; axis < 3; ++axis) {
        preview.position[axis] = request.position[axis];
        preview.angles[axis] = request.angles[axis];
    }
    preview.scale = request.scale;
}

void tick_drag_preview(void* world) noexcept {
    DragPreviewRequest request;
    std::uint64_t revision = 0;
    {
        std::lock_guard<std::mutex> lock(gPreviewMutex);
        request = gPreviewRequest;
        revision = gPreviewRevision;
    }
    DragPreviewLive& preview = gDragPreview;
    if (preview.object && preview.world != world)
        destroy_drag_preview(!world_alive(preview.world));
    if (!request.active) {
        if (preview.object || preview.model[0])
            destroy_drag_preview(false);
        return;
    }
    auto retire = [&] {
        destroy_drag_preview(false);
        std::lock_guard<std::mutex> lock(gPreviewMutex);
        if (gPreviewRevision == revision)
            gPreviewRequest = DragPreviewRequest{};
    };
    if (std::strncmp(preview.model, request.model, sizeof(preview.model)) != 0 ||
        preview.character != request.character) {
        destroy_drag_preview(false);
        std::memcpy(preview.model, request.model, sizeof(preview.model));
        preview.character = request.character;
    }
    if (request.hold) {
        const double now = wall_seconds();
        if (!preview.holding) {
            follow_drag_preview(request);
            preview.holding = true;
            preview.hold_until = now + kPreviewHoldSeconds;
            preview.hold_baseline_uid = drag_preview_max_existing_uid();
        }
        if (!preview.object || drag_preview_handed_off() || now >= preview.hold_until)
            retire();
        return;
    }
    if (gTicks.load(std::memory_order_relaxed) - request.stamp > kPreviewStaleTicks) {
        retire();
        return;
    }
    preview.holding = false;
    if (preview.failed)
        return;
    if (!preview.object) {
        spawn_drag_preview(request, world);
        return;
    }
    follow_drag_preview(request);
}

bool initialize_locked(std::uintptr_t client_base) noexcept {
    if (gReady.load(std::memory_order_acquire))
        return true;
    if (gFatal.load(std::memory_order_acquire))
        return false;
    if (!verify_modules(client_base))
        return false;
    install_destroy_hook();
    player_capture::set_scene_world_observer(&observe_scene_world);
    gReady.store(true, std::memory_order_release);
    return true;
}
}

void submit_desired(const Config& config) noexcept {
    try {
        std::atomic_store(&gDesired, std::make_shared<const Config>(config));
    } catch (...) {
    }
    gRejectedRows.store(config.rejected, std::memory_order_relaxed);
}

void submit_pose(const rig::PoseConfig& config) noexcept {
    try {
        std::atomic_store(&gDesiredPose, std::make_shared<const rig::PoseConfig>(config));
    } catch (...) {
        return;
    }
    gPoseRevision.fetch_add(1, std::memory_order_acq_rel);
}

std::shared_ptr<const RigInfo> rig_info(std::uint32_t uid) noexcept {
    if (!uid)
        return {};
    std::lock_guard<std::mutex> lock(gRigInfoMutex);
    for (const auto& slot : gRigInfos)
        if (slot && slot->uid == uid)
            return slot;
    return {};
}

bool initialize(std::uintptr_t client_base) noexcept {
    // The bridge worker owns this call; the spin lock also keeps a late retry
    // from racing a shutdown that is tearing the loader down.
    if (gLock.test_and_set(std::memory_order_acquire))
        return gReady.load(std::memory_order_acquire);
    const bool result = initialize_locked(client_base);
    gLock.clear(std::memory_order_release);
    return result;
}

bool available() noexcept {
    return gReady.load(std::memory_order_acquire);
}

void observe_scene_world(void* world) noexcept {
    if (!world)
        return;
    if (gObservedWorld.load(std::memory_order_relaxed) != world)
        gObservedWorld.store(world, std::memory_order_release);
}

void set_player_handle(std::uint32_t handle) noexcept {
    gPlayerHandle.store(handle, std::memory_order_release);
}

void set_drag_override(std::uint32_t uid, const float position[3], const float angles[3],
                       float scale) noexcept {
    if (!uid || !position || !angles)
        return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gDrag.active = true;
    gDrag.uid = uid;
    for (int axis = 0; axis < 3; ++axis) {
        gDrag.position[axis] = position[axis];
        gDrag.angles[axis] = angles[axis];
    }
    gDrag.scale = scale;
    ++gDragRevision;
}

void set_bone_drag_override(std::uint32_t uid, std::uint32_t key, const float angles[3]) noexcept {
    if (!uid || !rig::is_bone_key(key) || !angles)
        return;
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(angles[axis]) || std::abs(angles[axis]) > rig::kBoneAngleLimit)
            return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gBoneDrag.active = true;
    gBoneDrag.uid = uid;
    gBoneDrag.key = key;
    for (int axis = 0; axis < 3; ++axis)
        gBoneDrag.angles[axis] = angles[axis];
    ++gBoneDragRevision;
}

void clear_bone_drag_override() noexcept {
    std::lock_guard<std::mutex> lock(gDragMutex);
    if (!gBoneDrag.active)
        return;
    gBoneDrag.active = false;
    ++gBoneDragRevision;
}

void clear_drag_override() noexcept {
    std::lock_guard<std::mutex> lock(gDragMutex);
    if (gDrag.active)
        gDrag.active = false;
    ++gDragRevision;
}

void set_ik_drag_override(std::uint32_t uid, rig::Limb limb, const float target[3],
                          float roll) noexcept {
    if (!uid || !target || std::size_t(limb) >= rig::kLimbCount || !std::isfinite(roll))
        return;
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(target[axis]) || std::abs(target[axis]) > rig::kIkTargetLimit)
            return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gIkDrag.active = true;
    gIkDrag.uid = uid;
    gIkDrag.limb = limb;
    for (int axis = 0; axis < 3; ++axis)
        gIkDrag.target[axis] = target[axis];
    gIkDrag.roll = roll;
    gIkDrag.pelvis = false;
    gIkDrag.pole_mode = false;
    ++gIkDragRevision;
}

void set_ik_pole_drag_override(std::uint32_t uid, rig::Limb limb, const float pole[3]) noexcept {
    if (!uid || !pole || std::size_t(limb) >= rig::kLimbCount)
        return;
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(pole[axis]) || std::abs(pole[axis]) > rig::kIkWorldTargetLimit)
            return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gIkDrag.active = true;
    gIkDrag.uid = uid;
    gIkDrag.limb = limb;
    gIkDrag.pelvis = false;
    gIkDrag.pole_mode = true;
    for (int axis = 0; axis < 3; ++axis)
        gIkDrag.pole[axis] = pole[axis];
    ++gIkDragRevision;
}

void set_ik_pelvis_drag_override(std::uint32_t uid, float pelvis_z) noexcept {
    if (!uid || !std::isfinite(pelvis_z))
        return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gIkDrag.active = true;
    gIkDrag.uid = uid;
    gIkDrag.pelvis = true;
    gIkDrag.pole_mode = false;
    gIkDrag.pelvis_z = std::clamp(pelvis_z, -rig::kPelvisMax, rig::kPelvisMax);
    ++gIkDragRevision;
}

void clear_ik_drag_override() noexcept {
    std::lock_guard<std::mutex> lock(gDragMutex);
    if (!gIkDrag.active)
        return;
    gIkDrag.active = false;
    gIkDrag.pole_mode = false;
    ++gIkDragRevision;
}

void set_face_drag_override(std::uint32_t uid,
                            const std::array<std::int8_t, rig::kDetailCount>& details) noexcept {
    if (!uid)
        return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gFaceDrag.active = true;
    gFaceDrag.uid = uid;
    gFaceDrag.details = details;
    ++gFaceDragRevision;
}

void clear_face_drag_override() noexcept {
    std::lock_guard<std::mutex> lock(gDragMutex);
    if (!gFaceDrag.active)
        return;
    gFaceDrag.active = false;
    ++gFaceDragRevision;
}

std::uint64_t live_drag_fingerprint() noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
    };
    const auto mix_bool = [&mix](bool value) {
        const unsigned char byte = value ? 1 : 0;
        mix(&byte, 1);
    };
    std::lock_guard<std::mutex> lock(gDragMutex);
    mix_bool(gDrag.active);
    if (gDrag.active) {
        mix(&gDrag.uid, sizeof(gDrag.uid));
        mix(gDrag.position, sizeof(gDrag.position));
        mix(gDrag.angles, sizeof(gDrag.angles));
        mix(&gDrag.scale, sizeof(gDrag.scale));
    }
    mix_bool(gBoneDrag.active);
    if (gBoneDrag.active) {
        mix(&gBoneDrag.uid, sizeof(gBoneDrag.uid));
        mix(&gBoneDrag.key, sizeof(gBoneDrag.key));
        mix(gBoneDrag.angles, sizeof(gBoneDrag.angles));
    }
    mix_bool(gIkDrag.active);
    if (gIkDrag.active) {
        const auto limb = std::uint32_t(gIkDrag.limb);
        mix(&gIkDrag.uid, sizeof(gIkDrag.uid));
        mix(&limb, sizeof(limb));
        mix_bool(gIkDrag.pelvis);
        mix_bool(gIkDrag.pole_mode);
        if (gIkDrag.pelvis) {
            mix(&gIkDrag.pelvis_z, sizeof(gIkDrag.pelvis_z));
        } else if (gIkDrag.pole_mode) {
            mix(gIkDrag.pole, sizeof(gIkDrag.pole));
        } else {
            mix(gIkDrag.target, sizeof(gIkDrag.target));
            mix(&gIkDrag.roll, sizeof(gIkDrag.roll));
        }
    }
    mix_bool(gFaceDrag.active);
    if (gFaceDrag.active) {
        mix(&gFaceDrag.uid, sizeof(gFaceDrag.uid));
        mix(gFaceDrag.details.data(), gFaceDrag.details.size());
    }
    return hash;
}

void set_drag_preview(const char* model_path, bool is_character, const float position[3],
                      const float angles[3], float scale) noexcept {
    if (!model_path || !position || !angles) {
        clear_drag_preview();
        return;
    }
    DragPreviewRequest request{};
    request.active = true;
    request.character = is_character;
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(position[axis]) || !std::isfinite(angles[axis])) {
            clear_drag_preview();
            return;
        }
        request.position[axis] = position[axis];
        request.angles[axis] = angles[axis];
    }
    request.scale = std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
    const std::size_t length = strnlen(model_path, sizeof(request.wire));
    if (!length || length >= sizeof(request.wire) ||
        !scene_sandbox::normalize_vmdl_source_path(std::string_view(model_path, length),
                                                   request.model)) {
        clear_drag_preview();
        return;
    }
    std::memcpy(request.wire, model_path, length);
    request.stamp = gTicks.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(gPreviewMutex);
    gPreviewRequest = request;
    ++gPreviewRevision;
}

void hold_drag_preview_for_handoff() noexcept {
    std::lock_guard<std::mutex> lock(gPreviewMutex);
    if (!gPreviewRequest.active || gPreviewRequest.hold)
        return;
    gPreviewRequest.hold = true;
    ++gPreviewRevision;
}

void clear_drag_preview() noexcept {
    std::lock_guard<std::mutex> lock(gPreviewMutex);
    if (!gPreviewRequest.active)
        return;
    gPreviewRequest = DragPreviewRequest{};
    ++gPreviewRevision;
}

std::shared_ptr<const ClipCatalog> clip_catalog(const char* model, bool shared,
                                                const char* vpk_hint) noexcept {
    if (!model || !*model)
        return {};
    try {
        return clip_service::catalog(model, shared, vpk_hint ? vpk_hint : "");
    } catch (...) {
        return {};
    }
}

void set_clip_preview(std::uint32_t uid, std::uint32_t id, float time, int in_place) noexcept {
    if (!uid || !id || !std::isfinite(time) || time > rig::kClipMaxTime)
        return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gClipPreview.active = true;
    gClipPreview.uid = uid;
    gClipPreview.id = id;
    gClipPreview.time = time < 0.0f ? -1.0f : time;
    gClipPreview.in_place = std::int8_t(in_place < 0 ? -1 : in_place ? 1 : 0);
    ++gClipPreviewRevision;
}

void clear_clip_preview() noexcept {
    std::lock_guard<std::mutex> lock(gDragMutex);
    if (!gClipPreview.active)
        return;
    gClipPreview = ClipPreview{};
    ++gClipPreviewRevision;
}

bool clip_status(std::uint32_t uid, ClipStatus& out) noexcept {
    if (!uid)
        return false;
    std::lock_guard<std::mutex> lock(gClipMutex);
    for (const auto& slot : gClipStatus)
        if (slot.uid == uid) {
            out = slot;
            return true;
        }
    return false;
}

ClipMotionInfo clip_motion_info(std::uint32_t clip_id) noexcept {
    if (!clip_id)
        return {};
    try {
        const auto m = clip_service::motion_meta(clip_id);
        return ClipMotionInfo{m.state, m.speed, m.default_tie};
    } catch (...) {
        return {};
    }
}

int clip_root_motion_state(std::uint32_t clip_id) noexcept {
    if (!clip_id)
        return -1;
    try {
        return clip_service::root_motion_state(clip_id);
    } catch (...) {
        return -1;
    }
}

int clip_seamless_state(std::uint32_t clip_id) noexcept {
    if (!clip_id)
        return -1;
    try {
        return clip_service::seamless_state(clip_id);
    } catch (...) {
        return -1;
    }
}

ClipPoseState sample_clip_pose(std::uint32_t uid, std::uint32_t id, double time, bool loop,
                               bool in_place, ClipPose& out) noexcept {
    if (!uid || !id || !std::isfinite(time))
        return ClipPoseState::Failed;
    try {
        const auto info = rig_info(uid);
        const auto shape = info ? info->clip_shape : nullptr;
        if (!shape || !shape->bind)
            return ClipPoseState::Failed;
        std::shared_ptr<const clip_service::Prepared> prepared;
        switch (clip_service::prepared(shape, id, prepared)) {
        case clip_service::State::Loading:
            return ClipPoseState::Loading;
        case clip_service::State::Failed:
            return ClipPoseState::Failed;
        case clip_service::State::Ready:
            break;
        }
        if (!prepared || !prepared->clip)
            return ClipPoseState::Failed;
        const bool idle = info->preset == rig::Preset::Idle && info->idle_available && shape->idle &&
                          shape->idle->size() == shape->bind->size();
        const rig::Skeleton& base = idle ? *shape->idle : *shape->bind;
        thread_local std::vector<rig::BoneTransform> scratch;
        if (!clip_service::sample_positions(*prepared, base, time, loop, in_place, scratch,
                                            out.positions))
            return ClipPoseState::Failed;
        const auto& clip = *prepared->clip;
        out.time = float(vnmclip::clip_time(clip, time, loop));
        out.duration = clip.duration;
        out.frames = clip.frame_count;
        out.matched = std::uint32_t(prepared->binding.matched);
        out.bones = std::uint32_t(base.size());
        out.retargeted = prepared->retargeted;
        return ClipPoseState::Ready;
    } catch (...) {
        return ClipPoseState::Failed;
    }
}

void reset_cloth(std::uint32_t uid) noexcept {
    if (uid)
        gClothResetUid.store(uid, std::memory_order_release);
}

void request_clip_freeze(std::uint32_t uid) noexcept {
    if (!uid)
        return;
    {
        std::lock_guard<std::mutex> lock(gClipMutex);
        gFreezeReadyUid = 0;
        gFreezeBones.clear();
    }
    gFreezeUid.store(uid, std::memory_order_release);
}

bool take_clip_freeze(std::uint32_t uid, std::vector<rig::BoneOverride>& out) noexcept {
    std::lock_guard<std::mutex> lock(gClipMutex);
    if (!uid || gFreezeReadyUid != uid)
        return false;
    try {
        out = gFreezeBones;
    } catch (...) {
        return false;
    }
    gFreezeReadyUid = 0;
    gFreezeBones.clear();
    return true;
}

void set_view_camera(const double position[3], const double angles[3]) noexcept {
    if (!position || !std::isfinite(position[0]) || !std::isfinite(position[1]) ||
        !std::isfinite(position[2]))
        return;
    bool changed = false;
    for (int axis = 0; axis < 3; ++axis) {
        const double prev = gViewCamera[axis].load(std::memory_order_relaxed);
        if (std::abs(prev - position[axis]) > 1e-4)
            changed = true;
        gViewCamera[axis].store(position[axis], std::memory_order_relaxed);
    }
    if (angles && std::isfinite(angles[0]) && std::isfinite(angles[1]) &&
        std::isfinite(angles[2])) {
        for (int axis = 0; axis < 3; ++axis) {
            const double prev = gViewCameraAngles[axis].load(std::memory_order_relaxed);
            if (std::abs(prev - angles[axis]) > 1e-4)
                changed = true;
            gViewCameraAngles[axis].store(angles[axis], std::memory_order_relaxed);
        }
        gViewCameraAnglesSet.store(true, std::memory_order_release);
    }
    gViewCameraStamp.store(gTicks.load(std::memory_order_relaxed), std::memory_order_release);
    gViewCameraSet.store(true, std::memory_order_release);
    if (changed)
        gViewCameraRevision.fetch_add(1, std::memory_order_release);
}

void submit_timeline(std::shared_ptr<const anim::Timeline> timeline) noexcept {
    {
        std::lock_guard<std::mutex> lock(gAnimMutex);
        gAnimDesired = std::move(timeline);
        if (!gAnimDesired) {
            gAnimPlaying = false;
            gAnimScrubbing = false;
            gAnimScrubFx = true;
        }
    }
    gAnimRevision.fetch_add(1, std::memory_order_acq_rel);
}

void submit_constraints(std::shared_ptr<const stage_constraints::Config> constraints) noexcept {
    {
        std::lock_guard<std::mutex> lock(gAnimMutex);
        gStageConstraintsDesired = std::move(constraints);
    }
    gStageConstraintsRevision.fetch_add(1, std::memory_order_acq_rel);
}

void submit_speed_curve(std::shared_ptr<const speed_curve::Map> map) noexcept {
    std::lock_guard<std::mutex> lock(gAnimMutex);
    gAnimSpeedCurve = std::move(map);
}

void set_cinema_targets(std::uint32_t look_at_uid, std::uint32_t focus_uid) noexcept {
    gCinemaLookAtUid.store(look_at_uid, std::memory_order_relaxed);
    gCinemaFocusUid.store(focus_uid, std::memory_order_relaxed);
}

void set_fx_targets(const std::uint32_t* uids, std::size_t count) noexcept {
    for (std::size_t i = 0; i < kFxTargetCount; ++i)
        gFxTargetUids[i].store(uids && i < count ? uids[i] : 0u, std::memory_order_relaxed);
}

void set_shot_clock(double shot_time) noexcept {
    gShotTime.store(std::isfinite(shot_time) ? shot_time : -1.0, std::memory_order_release);
    gShotStamp.store(gTicks.load(std::memory_order_relaxed), std::memory_order_release);
}

void set_anim_playing(bool playing) noexcept {
    std::lock_guard<std::mutex> lock(gAnimMutex);
    const bool was = gAnimPlaying;
    gAnimPlaying = playing && gAnimDesired;
    gAnimRestart = gAnimPlaying && !was ? true : gAnimPlaying && gAnimRestart;
    gAnimClockOut.playing = gAnimPlaying;
    gAnimClockOut.fx_active =
        gAnimPlaying || (gAnimScrubbing && gAnimScrubFx) || gAnimClockOut.shot ||
        gAnimClockOut.replay;
}

void set_anim_loop_range(bool active, double start, double end) noexcept {
    std::lock_guard<std::mutex> lock(gAnimMutex);
    gAnimLoopRangeActive = active && std::isfinite(start) && std::isfinite(end) &&
                           end > start + anim::kPlaybackEndMin;
    if (gAnimLoopRangeActive) {
        gAnimLoopStart = std::max(0.0, start);
        gAnimLoopEnd = std::max(gAnimLoopStart + anim::kPlaybackEndMin, end);
    } else {
        gAnimLoopStart = 0.0;
        gAnimLoopEnd = 0.0;
    }
}

void set_anim_scrub(double time, double duration_override, bool fx_active) noexcept {
    if (!std::isfinite(time))
        return;
    std::lock_guard<std::mutex> lock(gAnimMutex);
    gAnimScrubbing = true;
    gAnimScrubFx = fx_active;
    gAnimScrubTime = std::max(0.0, time);
    gAnimScrubDuration = std::isfinite(duration_override) && duration_override > 0.0
                             ? duration_override
                             : 0.0;
    gAnimClockOut.time = gAnimScrubTime;
    gAnimClockOut.scrubbing = true;
    gAnimClockOut.fx_active =
        gAnimPlaying || fx_active || gAnimClockOut.shot || gAnimClockOut.replay;
}

void clear_anim_scrub() noexcept {
    std::lock_guard<std::mutex> lock(gAnimMutex);
    gAnimScrubbing = false;
    gAnimScrubFx = true;
    gAnimScrubDuration = 0.0;
    gAnimClockOut.scrubbing = false;
    gAnimClockOut.fx_active = gAnimPlaying || gAnimClockOut.shot || gAnimClockOut.replay;
}

void clear_anim_overrides() noexcept {
    reset_anim_transport();
}

AnimClock anim_clock() noexcept {
    std::lock_guard<std::mutex> lock(gAnimMutex);
    return gAnimClockOut;
}

void set_onion_skin_target(std::uint32_t uid) noexcept {
    gOnionTarget.store(uid, std::memory_order_release);
}
std::shared_ptr<const OnionSkinSnapshot> onion_skin() noexcept {
    std::lock_guard<std::mutex> lock(gOnionMutex);
    return gOnion;
}

void set_session_clock(double replay_time, bool moving) noexcept {
    gReplayTime.store(std::isfinite(replay_time) ? replay_time : 0.0, std::memory_order_release);
    gReplayMoving.store(moving && std::isfinite(replay_time), std::memory_order_release);
    gReplayStamp.store(gTicks.load(std::memory_order_relaxed), std::memory_order_release);
}

void set_stage_timescale(double speed) noexcept {
    gStageTimescale.store(std::isfinite(speed) ? std::clamp(speed, 0.05, 4.0) : 1.0,
                          std::memory_order_release);
}

double stage_timescale() noexcept {
    return gStageTimescale.load(std::memory_order_acquire);
}

std::array<env::DirectionalEmitter, env::kMaxFluidEmitters> gPlumes{};
std::uint32_t gPlumeCount = ~0u;
std::array<fog::FogVolume, fog::kMaxFogVolumes> gFogVolumes{};
std::uint32_t gFogVolumeCount = ~0u;
std::array<fog::StageLightScatter, fog::kMaxFogScatterLights> gFogScatterLights{};
std::uint32_t gFogScatterLightCount = ~0u;

bool same_emitter(const env::DirectionalEmitter& a, const env::DirectionalEmitter& b) noexcept {
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}

template <typename T, std::size_t N>
bool same_array(const std::array<T, N>& a, std::uint32_t count_a, const std::array<T, N>& b,
                std::uint32_t count_b) noexcept {
    if (count_a != count_b)
        return false;
    for (std::uint32_t i = 0; i < count_a; ++i)
        if (std::memcmp(&a[i], &b[i], sizeof(T)) != 0)
            return false;
    return true;
}

bool gPlumesPublished = false;

void publish_plumes(const Config* config, bool force = true) noexcept {
    if (!force && gPlumesPublished)
        return;
    std::array<env::DirectionalEmitter, env::kMaxFluidEmitters> next{};
    const std::uint32_t count = config ? scene_sandbox::collect_plume_emitters(
                                             *config, next.data(), std::uint32_t(next.size()))
                                       : 0u;
    if (!same_array(next, count, gPlumes, gPlumeCount)) {
        gPlumes = next;
        gPlumeCount = count;
        weather_runtime::set_emitters(count ? gPlumes.data() : nullptr, count);
    }

    std::array<fog::FogVolume, fog::kMaxFogVolumes> next_fog{};
    const std::uint32_t fog_count =
        config ? scene_sandbox::collect_fog_volumes(*config, next_fog.data(),
                                                    std::uint32_t(next_fog.size()))
               : 0u;
    if (!same_array(next_fog, fog_count, gFogVolumes, gFogVolumeCount)) {
        gFogVolumes = next_fog;
        gFogVolumeCount = fog_count;
        weather_runtime::set_fog_volumes(fog_count ? gFogVolumes.data() : nullptr, fog_count);
    }

    std::array<fog::StageLightScatter, fog::kMaxFogScatterLights> next_lights{};
    bool has_beam_haze = false;
    if (config) {
        const std::uint32_t cn = std::min<std::uint32_t>(config->count, scene_sandbox::kMaxItems);
        for (std::uint32_t i = 0; i < cn; ++i) {
            if (config->items[i].is_light && config->items[i].visible() &&
                config->items[i].beam_haze() && config->items[i].haze_intensity > 1e-4f) {
                has_beam_haze = true;
                break;
            }
        }
    }
    const std::uint32_t light_count =
        (config && (fog_count > 0 || has_beam_haze))
            ? scene_sandbox::collect_fog_scatter_lights(*config, next_lights.data(),
                                                        std::uint32_t(next_lights.size()))
            : 0u;
    if (!same_array(next_lights, light_count, gFogScatterLights, gFogScatterLightCount)) {
        gFogScatterLights = next_lights;
        gFogScatterLightCount = light_count;
        weather_runtime::set_fog_scatter_lights(
            light_count ? gFogScatterLights.data() : nullptr, light_count);
    }

    std::array<hero_relight::IsolationLight, hero_relight::kMaxIsolationLights> next_iso{};
    const std::uint32_t iso_count =
        config ? hero_relight::collect_isolation_lights(*config, next_iso.data(),
                                                        std::uint32_t(next_iso.size()))
               : 0u;
    hero_relight::submit_lights(iso_count ? next_iso.data() : nullptr, iso_count);
    if (config)
        custom_mesh_dx11::submit_scene(*config);
    else
        custom_mesh_dx11::clear_scene();
    gPlumesPublished = (config != nullptr);
}

void clear_plumes() noexcept {
    gPlumesPublished = false;
    gPlumeCount = 0;
    gFogVolumeCount = 0;
    gFogScatterLightCount = 0;
    weather_runtime::clear_emitters();
    weather_runtime::clear_fog_volumes();
    weather_runtime::clear_fog_scatter_lights();
    hero_relight::clear_lights();
    custom_mesh_dx11::clear_scene();
}

void tick_on_game_thread() noexcept {
    gTicks.fetch_add(1, std::memory_order_relaxed);
    const bool stopping = gShutdownRequested.load(std::memory_order_acquire) != 0;
    if (!gReady.load(std::memory_order_acquire) && !stopping)
        return;
    if (gLock.test_and_set(std::memory_order_acquire))
        return;
    gOwnsSandboxLock = true;
    struct Unlock {
        std::atomic_flag& lock;
        ~Unlock() {
            gOwnsSandboxLock = false;
            lock.clear(std::memory_order_release);
        }
    } unlock{gLock};
    auto clear_session_overrides = []() noexcept {
        clear_drag_override();
        clear_bone_drag_override();
        clear_ik_drag_override();
        clear_face_drag_override();
        clear_clip_preview();
        clear_drag_preview();
        reset_anim_transport();
        gFreezeUid.store(0, std::memory_order_release);
        gClothResetUid.store(0, std::memory_order_release);
    };
    auto drop_destroyed_world = [&]() noexcept {
        dolly::map_edit_runtime::on_world_destroyed(gWorld.load(std::memory_order_acquire));
        clear_session_overrides();
        destroy_drag_preview(true);
        drop_all(true);
        clear_plumes();
        set_look_config({}, nullptr);
        gWorld.store(nullptr, std::memory_order_release);
        gWorldReady.store(0, std::memory_order_relaxed);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
        gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
    };
    auto sync_map_edits = [&](void* active_world) noexcept {
        void* owned_ptrs[dolly::map_edit_runtime::kMaxExcludedObjects]{};
        std::size_t owned_n = 0;
        auto push_owned = [&](void* ptr) noexcept {
            if (ptr && owned_n < dolly::map_edit_runtime::kMaxExcludedObjects)
                owned_ptrs[owned_n++] = ptr;
        };
        for (std::size_t i = 0; i < gLiveCount; ++i) {
            push_owned(gLive[i].object);
            for (std::uint32_t f = 0; f < gLive[i].barn_count; ++f)
                push_owned(gLive[i].barn[f]);
            push_owned(gLive[i].drop_shadow);
        }
        push_owned(gDragPreview.object);
        dolly::map_edit_runtime::set_dolly_owned_objects(owned_ptrs, owned_n);
        const auto map_cfg = dolly::editor_map_edit_snapshot();
        const bool pick_active = map_cfg && (map_cfg->piece_pick_mode || map_cfg->lamp_pick_mode ||
                                             map_cfg->all_lights_off);
        static bool last_pick_active = false;
        const bool pick_rising = pick_active && !last_pick_active;
        last_pick_active = pick_active;
        if (active_world && map_cfg && (pick_active || map_cfg->count > 0)) {
            static double last_world_scan = 0.0;
            static void* last_scanned_world = nullptr;
            const double now_s = wall_seconds();
            if (pick_rising || active_world != last_scanned_world ||
                now_s - last_world_scan >= 0.45) {
                last_world_scan = now_s;
                last_scanned_world = active_world;
                dolly::map_edit_runtime::scan_scene_world(active_world, 0u);
            }
        }
        dolly::map_edit_runtime::sync_desired_with_generation(
            map_cfg.get(), active_world, gWorldGeneration.load(std::memory_order_acquire),
            gScene, gSyncFlags, gSetBounds, gMeshBounds, gObjectBounds);
    };
    if (stopping) {
        clear_session_overrides();
        publish_onion(nullptr);
        gOnionCache = OnionCache{};
        void* dying = gWorld.load(std::memory_order_acquire);
        const bool world_alive_now = dying && world_alive(dying);
        dolly::map_edit_runtime::reset_on_disconnect(world_alive_now, gScene, gSyncFlags,
                                                     gSetBounds, gMeshBounds, gObjectBounds);
        destroy_drag_preview(!(gDragPreview.world && gDragPreview.world == dying &&
                               world_alive_now));
        drop_all(!world_alive_now);
        clear_plumes();
        set_look_config({}, nullptr);
        release_models();
        gWorld.store(nullptr, std::memory_order_release);
        gWorldReady.store(0, std::memory_order_relaxed);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
        gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
        gShutdownDone.store(1, std::memory_order_release);
        return;
    }
    if (void* killed = gKilledWorld.exchange(nullptr, std::memory_order_acq_rel)) {
        if (killed == gWorld.load(std::memory_order_acquire))
            drop_destroyed_world();
    }
    void* world = gWorld.load(std::memory_order_acquire);
    if (world && !world_alive(world)) {
        drop_destroyed_world();
        world = nullptr;
        set_error(Error::WorldStale, "The replay scene world was destroyed; handles dropped.");
    }
    if (!world) {
        void* observed = gObservedWorld.load(std::memory_order_acquire);
        if (observed && world_alive(observed)) {
            world = observed;
            gWorld.store(observed, std::memory_order_release);
            gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
            gWorldReady.store(1, std::memory_order_relaxed);
            set_error(Error::None, "");
        } else if (observed && gLastError.load(std::memory_order_relaxed) == 0) {
            std::uint32_t reg_count = 0;
            std::uintptr_t obs_vt = 0;
            probe_world_diag(observed, reg_count, obs_vt);
            char diag[192]{};
            std::snprintf(diag, sizeof(diag),
                          "Observed world 0x%llx rejected (vt_rva=0x%llx, reg_count=%u).",
                          static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(observed)),
                          static_cast<unsigned long long>(obs_vt > gSceneBase ? obs_vt - gSceneBase : obs_vt),
                          reg_count);
            set_error(Error::None, diag);
        }
    }
    if (!world) {
        advance_anim_clock(advance_stage_clock());
        return;
    }
    poll_pending_models();
    tick_drag_preview(world);
    std::shared_ptr<const Config> desired = std::atomic_load(&gDesired);
    if (!desired) {
        if (gPlumeCount)
            clear_plumes();
        set_look_config({}, nullptr);
        sync_map_edits(world);
        advance_anim_clock(advance_stage_clock());
        return;
    }
    DragOverride drag{};
    std::uint64_t drag_revision = 0;
    BoneDragOverride bone_drag{};
    std::uint64_t bone_revision = 0;
    IkDragOverride ik_drag{};
    std::uint64_t ik_revision = 0;
    FaceDragOverride face_drag{};
    std::uint64_t face_revision = 0;
    ClipPreview preview{};
    {
        std::lock_guard<std::mutex> lock(gDragMutex);
        drag = gDrag;
        drag_revision = gDragRevision;
        bone_drag = gBoneDrag;
        bone_revision = gBoneDragRevision;
        ik_drag = gIkDrag;
        ik_revision = gIkDragRevision;
        face_drag = gFaceDrag;
        face_revision = gFaceDragRevision;
        preview = gClipPreview;
    }
    gBoneDragLive = bone_drag;
    gIkDragLive = ik_drag;
    gFaceDragLive = face_drag;
    if (preview.active && (!gClipPreviewLive.active || gClipPreviewLive.uid != preview.uid ||
                           gClipPreviewLive.id != preview.id))
        gClipPreviewStart = wall_seconds();
    gClipPreviewLive = preview;
    const StageStep stage_step = advance_stage_clock();
    {
        gClothClock.shot_live = stage_step.shot_live;
        gClothClock.shot = stage_step.shot;
        gClothClock.moving = stage_step.moving;
        gClothClock.replay = stage_step.replay;
        gClothClock.timescale = stage_step.timescale;
    }
    advance_anim_clock(stage_step);
    {
        const std::uint32_t con_rev = gStageConstraintsRevision.load(std::memory_order_acquire);
        if (con_rev != gAppliedConstraintsRevision) {
            std::lock_guard<std::mutex> lock(gAnimMutex);
            gStageConstraints = gStageConstraintsDesired;
            gAppliedConstraintsRevision = con_rev;
        }
    }
    const bool anim_moves = gAnim && !gAnim->moves.empty();
    const bool constraints_active =
        gStageConstraints && gStageConstraints->constraint_count > 0;
    const bool anim_changed =
        anim_moves && (gAnimTime != gAnimShownTime || gAppliedAnimRevision != gAnimMovesRevision);
    const bool constraints_changed =
        constraints_active &&
        (gAnimTime != gAnimShownTime ||
         gAppliedConstraintsRevision != gStageConstraintsShownRevision || anim_changed);
    const auto revision = gLoadRevision.load(std::memory_order_acquire);
    const auto generation = gWorldGeneration.load(std::memory_order_acquire);
    const auto pose_revision = gPoseRevision.load(std::memory_order_acquire);
    const bool has_cam_lights = light_mount::has_dynamic_mounts(*desired);
    const auto cam_rev = gViewCameraRevision.load(std::memory_order_acquire);
    const bool has_non_cam_mounts = [&]() noexcept {
        for (std::uint32_t i = 0; i < desired->count; ++i) {
            const auto& it = desired->items[i];
            if (!it.is_light)
                continue;
            if ((it.mount_mode >= light_mount_wire::kMountMounted) ||
                it.lock_on_mode != light_mount_wire::kLockOff)
                return true;
        }
        return false;
    }();
    const bool cam_lights_changed =
        has_non_cam_mounts ||
        (has_cam_lights && gViewCameraSet.load(std::memory_order_acquire) &&
         gViewCameraAnglesSet.load(std::memory_order_acquire) &&
         cam_rev != gAppliedCamLightRevision);
    // Nothing changed: leave before the 42 KiB private copy. A stationary frame
    // of a 120 fps drag must stay cheap.
    static Config override_config;
    static bool override_used = false;
    if (desired->sequence == gAppliedSequence && revision == gAppliedLoadRevision &&
        gHandlesGeneration == generation && drag_revision == gAppliedDragRevision &&
        pose_revision == gAppliedPoseRevision && bone_revision == gAppliedBoneDragRevision &&
        ik_revision == gAppliedIkDragRevision && face_revision == gAppliedFaceDragRevision &&
        !anim_changed && anim_moves == gAnimMoves && !constraints_changed &&
        constraints_active == gStageConstraintsActive && !cam_lights_changed) {
        const Config& current = override_used ? override_config : *desired;
        set_look_config(desired, &current);
        animate_clips(current);
        sync_appearance(current);
        publish_plumes(&current, false);
        flush_shadow_refreshes(current, world, drag,
                               stage_step.shot_live || gAnimClockMoving || gAnimScrubbingLive);
        sync_map_edits(world);
        return;
    }
    const bool pose_changed = pose_revision != gAppliedPoseRevision;
    if (pose_changed)
        gAppliedPose = std::atomic_load(&gDesiredPose);
    const Config* effective = desired.get();
    override_used = false;
    if (drag.active || anim_moves || constraints_active || has_cam_lights) {
        override_config = *desired;
        if (anim_moves && apply_anim_moves(override_config))
            override_used = true;
        if (constraints_active && apply_stage_constraints(override_config))
            override_used = true;
        if (has_cam_lights) {
            static std::array<light_mount::ChaseState, light_mount::kMaxChaseStates> gChaseStates{};
            static double gLastMountWall = 0.0;
            const double now_wall = wall_seconds();
            const float dt_mount = (gLastMountWall > 0.0 && now_wall > gLastMountWall)
                                       ? static_cast<float>(std::min(now_wall - gLastMountWall, 0.1))
                                       : 0.016f;
            gLastMountWall = now_wall;
            const double eval_time = (stage_step.shot_live || gAnimClockMoving || gAnimScrubbingLive)
                                         ? gAnimTime
                                         : (stage_step.replay >= 0.0 ? stage_step.replay : now_wall);

            std::array<light_mount::TargetPose, scene_sandbox::kMaxItems + 32> targets{};
            std::size_t target_count = 0;
            // 1. Stage placed items (including bone anchors for characters).
            for (std::uint32_t i = 0; i < override_config.count && target_count < targets.size(); ++i) {
                const auto& it = override_config.items[i];
                if (!it.uid || it.is_light)
                    continue;
                auto& tp = targets[target_count++];
                tp = light_mount::TargetPose{};
                tp.uid = it.uid;
                for (int a = 0; a < 3; ++a)
                    tp.origin[a] = it.position[a];
                tp.yaw_deg = it.angles[1];
                // Fill live rig bone anchors when available.
                for (std::size_t li = 0; li < gLiveCount; ++li) {
                    if (gLive[li].state.uid != it.uid || !gLive[li].rig)
                        continue;
                    const auto& af = gLive[li].rig->attach_frames;
                    const std::uint32_t av = gLive[li].rig->attach_valid;
                    // Map DLYLGT02 anchor IDs to the exact rig::AttachPoint enum values!
                    constexpr std::pair<std::uint8_t, int> kMap[] = {
                        {light_mount_wire::kAnchorPelvis, int(rig::AttachPoint::Pelvis)},
                        {light_mount_wire::kAnchorChest, int(rig::AttachPoint::Chest)},
                        {light_mount_wire::kAnchorHead, int(rig::AttachPoint::Head)},
                        {light_mount_wire::kAnchorHandL, int(rig::AttachPoint::HandL)},
                        {light_mount_wire::kAnchorHandR, int(rig::AttachPoint::HandR)},
                    };
                    for (const auto& m : kMap) {
                        if (m.second < int(rig::kAttachPointCount) &&
                            (av & (1u << m.second)) != 0u) {
                            for (int a = 0; a < 3; ++a)
                                tp.anchors[m.first][a] = af[m.second].position[a];
                            tp.anchor_valid[m.first] = true;
                        }
                    }
                    break;
                }
            }
            // 2. Live Replay hero poses (UID = 0x80000000 | entity_index).
            float hero_origins[32][3]{};
            std::uint32_t hero_slots[32]{};
            const std::uint32_t hero_n =
                weather_runtime::live_hero_poses(hero_origins, hero_slots, 32u);
            for (std::uint32_t hi = 0; hi < hero_n && target_count < targets.size(); ++hi) {
                auto& tp = targets[target_count++];
                tp = light_mount::TargetPose{};
                tp.uid = light_mount_wire::kReplayUidBit | (hero_slots[hi] & 0x3FFFu);
                for (int a = 0; a < 3; ++a)
                    tp.origin[a] = hero_origins[hi][a];
                tp.yaw_deg = 0.0f;
            }

            double cam_pos[3]{}, cam_ang[3]{};
            const bool have_cam = gViewCameraSet.load(std::memory_order_acquire) &&
                                  gViewCameraAnglesSet.load(std::memory_order_acquire);
            if (have_cam) {
                for (int axis = 0; axis < 3; ++axis) {
                    cam_pos[axis] = gViewCamera[axis].load(std::memory_order_relaxed);
                    cam_ang[axis] = gViewCameraAngles[axis].load(std::memory_order_relaxed);
                }
                gAppliedCamLightRevision = cam_rev;
            }
            if (light_mount::resolve_light_mounts(
                    override_config, targets.data(), target_count,
                    have_cam ? cam_pos : nullptr, have_cam ? cam_ang : nullptr,
                    eval_time, dt_mount, gChaseStates.data(), gChaseStates.size(),
                    false))
                override_used = true;
        }
        if (drag.active &&
            scene_sandbox::apply_drag_override(override_config, drag.uid, drag.position,
                                               drag.angles, drag.scale))
            override_used = true;
        if (override_used)
            effective = &override_config;
    }
    gAnimMoves = anim_moves;
    gStageConstraintsActive = constraints_active;
    gAnimShownTime = gAnimTime;
    gAnimMovesRevision = anim_moves ? gAppliedAnimRevision : 0u;
    gStageConstraintsShownRevision = constraints_active ? gAppliedConstraintsRevision : 0u;
    for (std::size_t index = 0; index < gLiveCount; ++index)
        gReconcileInput[index] = gLive[index].state;
    const Plan plan = scene_sandbox::reconcile(*effective, gReconcileInput.data(), gLiveCount,
                                               gHandlesGeneration, generation);
    set_look_config(desired, effective);
    apply_plan(plan, *effective, world);
    // Topological multi-actor solve order (C5-6): ensure any parent actor
    // referenced by another actor's IK Object+Bone space, PropAttach, or
    // DLYCON01 Stage constraint solves before dependent children on this frame.
    std::size_t solve_order[scene_sandbox::kMaxItems]{};
    const std::size_t live_n = build_rig_solve_order(solve_order);
    bool moved_this_tick[scene_sandbox::kMaxItems]{};
    for (std::size_t k = 0; k < live_n; ++k) {
        const std::uint32_t uid = gLive[k].state.uid;
        if (!uid)
            continue;
        if ((drag.active && uid == drag.uid) || anim_changed || constraints_changed)
            moved_this_tick[k] = true;
        else if (gLive[k].state.position[0] != gReconcileInput[k].position[0] ||
                 gLive[k].state.position[1] != gReconcileInput[k].position[1] ||
                 gLive[k].state.position[2] != gReconcileInput[k].position[2] ||
                 gLive[k].state.angles[0] != gReconcileInput[k].angles[0] ||
                 gLive[k].state.angles[1] != gReconcileInput[k].angles[1] ||
                 gLive[k].state.angles[2] != gReconcileInput[k].angles[2] ||
                 gLive[k].state.scale != gReconcileInput[k].scale)
            moved_this_tick[k] = true;
    }
    if (pose_changed) {
        for (std::size_t ord = 0; ord < live_n; ++ord) {
            const std::size_t index = solve_order[ord];
            if (!gLive[index].rig || !gLive[index].object)
                continue;
            if (const Item* item = effective->find(gLive[index].state.uid)) {
                sync_mesh_mask(gLive[index]);
                apply_rig_pose(gLive[index], *item);
                sync_drop_shadow(gLive[index], *item, true);
            }
        }
        gAppliedPoseRevision = pose_revision;
    } else if (bone_revision != gAppliedBoneDragRevision ||
               ik_revision != gAppliedIkDragRevision ||
               face_revision != gAppliedFaceDragRevision) {
        const std::uint32_t current = bone_drag.active ? bone_drag.uid : 0;
        const std::uint32_t current_ik = ik_drag.active ? ik_drag.uid : 0;
        const std::uint32_t current_face = face_drag.active ? face_drag.uid : 0;
        bool solved_any[scene_sandbox::kMaxItems]{};
        for (std::size_t ord = 0; ord < live_n; ++ord) {
            const std::size_t index = solve_order[ord];
            if (!gLive[index].rig || !gLive[index].object)
                continue;
            const std::uint32_t uid = gLive[index].state.uid;
            bool dirty = uid && (uid == current || uid == gBoneDragSolvedUid ||
                                 uid == current_ik || uid == gIkDragSolvedUid ||
                                 uid == current_face || uid == gFaceDragSolvedUid);
            if (!dirty && uid) {
                rig::Pose keyed;
                if (const rig::Pose* cp = shown_pose(uid, keyed)) {
                    for (const auto& lt : cp->ik.limbs) {
                        if (!lt.enabled)
                            continue;
                        for (std::size_t k = 0; k < live_n; ++k) {
                            if (!solved_any[k])
                                continue;
                            const std::uint32_t puid = gLive[k].state.uid;
                            if ((lt.target_space == rig::IkSpace::Object &&
                                 lt.target_space_uid == puid) ||
                                (lt.pole_mode == rig::PoleMode::Position &&
                                 lt.pole_space == rig::IkSpace::Object &&
                                 lt.pole_space_uid == puid)) {
                                dirty = true;
                                break;
                            }
                        }
                        if (dirty)
                            break;
                    }
                }
            }
            if (!dirty)
                continue;
            if (const Item* item = effective->find(uid)) {
                apply_rig_pose(gLive[index], *item);
                sync_drop_shadow(gLive[index], *item, true);
                solved_any[index] = true;
            }
        }
    }
    gBoneDragSolvedUid = bone_drag.active ? bone_drag.uid : 0;
    gAppliedBoneDragRevision = bone_revision;
    gIkDragSolvedUid = ik_drag.active ? ik_drag.uid : 0;
    gAppliedIkDragRevision = ik_revision;
    gFaceDragSolvedUid = face_drag.active ? face_drag.uid : 0;
    gAppliedFaceDragRevision = face_revision;
    animate_clips(*effective, moved_this_tick);
    sync_appearance(*effective);
    publish_plumes(effective);
    flush_shadow_refreshes(*effective, world, drag,
                           stage_step.shot_live || gAnimClockMoving || gAnimScrubbingLive);
    sync_map_edits(world);
    gAppliedSequence = effective->sequence;
    gAppliedLoadRevision = revision;
    gHandlesGeneration = generation;
    gAppliedDragRevision = drag_revision;
}

void shutdown() noexcept {
    publish_onion(nullptr);
    gOnionTarget.store(0, std::memory_order_release);
    gOnionCache = OnionCache{};
    if (!gReady.exchange(false, std::memory_order_acq_rel)) {
        gShutdownRequested.store(0, std::memory_order_release);
        gShutdownDone.store(0, std::memory_order_release);
        release_models();
        return;
    }
    // The scene system must be touched on the game/render thread. Ask the next
    // tick to delete, and give it a bounded moment before invalidating instead.
    gShutdownRequested.store(1, std::memory_order_release);
    gShutdownDone.store(0, std::memory_order_release);
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (!gWorld.load(std::memory_order_acquire) ||
            gShutdownDone.load(std::memory_order_acquire))
            break;
        Sleep(5);
    }
    bool acquired = false;
    for (int attempt = 0; attempt < 200; ++attempt) {
        if (!gLock.test_and_set(std::memory_order_acquire)) {
            acquired = true;
            break;
        }
        Sleep(1);
    }
    if (acquired) {
        gOwnsSandboxLock = true;
        const bool game_thread_drained =
            !gWorld.load(std::memory_order_acquire) ||
            gShutdownDone.load(std::memory_order_acquire) != 0;
        dolly::map_edit_runtime::reset_on_disconnect(false, gScene, gSyncFlags, gSetBounds,
                                                     gMeshBounds, gObjectBounds);
        destroy_drag_preview(true);
        drop_all(true);
        // Only destroy ResourceSystem manifests here when the game thread has
        // already drained; never call gDestroyManifest concurrently with a
        // stalled engine frame.
        if (game_thread_drained)
            release_models();
        gWorld.store(nullptr, std::memory_order_release);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
        gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
        gPlumeCount = ~0u;
        set_look_config({}, nullptr);
        gOwnsSandboxLock = false;
        gLock.clear(std::memory_order_release);
    } else {
        // The game thread still owns gLock: never clear a lock we do not hold.
        gWorld.store(nullptr, std::memory_order_release);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
    }
    gShutdownRequested.store(0, std::memory_order_release);
    gShutdownDone.store(0, std::memory_order_release);
    gWorldReady.store(0, std::memory_order_relaxed);
    player_capture::set_scene_world_observer(nullptr);
    uninstall_destroy_hook();
    clear_drag_override();
    clear_bone_drag_override();
    clear_ik_drag_override();
    clear_face_drag_override();
    clear_clip_preview();
    clear_drag_preview();
    gFreezeUid.store(0, std::memory_order_release);
    gClothResetUid.store(0, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(gClipMutex);
        gClipStatus.fill(ClipStatus{});
        gFreezeReadyUid = 0;
        gFreezeBones.clear();
    }
    clip_service::stop();
    reset_anim_transport();
    {
        std::lock_guard<std::mutex> lock(gAnimMutex);
        gAnimDesired.reset();
        gStageConstraintsDesired.reset();
    }
    gAnimRevision.fetch_add(1, std::memory_order_acq_rel);
    gStageConstraintsRevision.fetch_add(1, std::memory_order_acq_rel);
    std::atomic_store(&gDesired, std::shared_ptr<const Config>{});
    std::atomic_store(&gDesiredPose, std::shared_ptr<const rig::PoseConfig>{});
    weather_runtime::clear_emitters();
    gPoseRevision.fetch_add(1, std::memory_order_acq_rel);
    clear_rig_infos();
}

SceneSandboxRuntimeStatus status() noexcept {
    SceneSandboxRuntimeStatus result{};
    result.available = gReady.load(std::memory_order_acquire) ? 1u : 0u;
    result.world_ready = gWorldReady.load(std::memory_order_relaxed);
    result.spawned_props = gSpawnedProps.load(std::memory_order_relaxed);
    result.spawned_lights = gSpawnedLights.load(std::memory_order_relaxed);
    result.pending_items = gPendingItems.load(std::memory_order_relaxed);
    result.rejected_rows = gRejectedRows.load(std::memory_order_relaxed);
    result.world_generation = gWorldGeneration.load(std::memory_order_relaxed);
    result.last_error = gLastError.load(std::memory_order_relaxed);
    result.ticks = gTicks.load(std::memory_order_relaxed);
    result.last_owner_handle = gLastOwnerHandle.load(std::memory_order_relaxed);
    result.rigged_characters = gRiggedCount.load(std::memory_order_relaxed);
    result.drop_shadows = gDropShadows.load(std::memory_order_relaxed);
    result.mesh_masks = gMeshMaskReady ? 1u : 0u;
    result.attached_props = gAttachedProps.load(std::memory_order_relaxed);
    result.drag_preview = gPreviewShown.load(std::memory_order_relaxed);
    result.drag_preview_posed = gPreviewPosed.load(std::memory_order_relaxed);
    result.world_ptr = reinterpret_cast<std::uint64_t>(gWorld.load(std::memory_order_acquire));
    std::uint32_t loading = 0, failed = 0, cached = 0;
    for (const auto& slot : gSlots) {
        switch (LoadState(slot.state.load(std::memory_order_acquire))) {
        case LoadState::Pending:
            ++loading;
            break;
        case LoadState::Failed:
            ++failed;
            break;
        case LoadState::Ready:
            ++cached;
            break;
        case LoadState::Empty:
            break;
        }
    }
    result.loading_models = loading;
    result.failed_models = failed;
    result.model_cache_entries = cached;
    return result;
}

// Copies the last error text under the writer's lock, so a reader never sees
// a torn message. Empty when a writer keeps the lock past a short spin.
std::size_t copy_last_error(char* dst, std::size_t cap) noexcept {
    if (!dst || !cap)
        return 0;
    dst[0] = 0;
    for (int spin = 0; spin < 64; ++spin) {
        if (!gErrorLock.test_and_set(std::memory_order_acquire)) {
            std::snprintf(dst, cap, "%s", gLastErrorText);
            gErrorLock.clear(std::memory_order_release);
            return std::strlen(dst);
        }
        std::this_thread::yield();
    }
    return 0;
}

}
