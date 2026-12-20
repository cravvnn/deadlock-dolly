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
#include "dolly_stage_constraints.hpp"
#include "dolly_blocking_overlay.hpp"
#include "dolly_clip_service.hpp"
#include "dolly_rig_appearance.hpp"
#include "dolly_rig_cloth.hpp"
#include "dolly_rig_expressions.hpp"
#include "dolly_rig_ik.hpp"
#include "dolly_rig_morphs.hpp"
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
    // Build 6905: verified against retained 6897 scenesystem.dll.
    {0x952EC0, 0x61E808, 0x14CCF0, 0x955338, 0x955340, 0xCEC30, 0x0D8F20, 0x0DA780, 0x0D8890,
     0x0D3290, 0x0DBE10, 0x0D3780, 0x0D6FA0, 0x0DBC10, 0x04E720, 0x04E790, 0x17FE22,
     kMeshMaskSetterBytes6905, sizeof(kMeshMaskSetterBytes6905), 0x569AC, kSceneFlexGateBytes6905,
     sizeof(kSceneFlexGateBytes6905), 0x5D155, 0x4DEA5D, 0x4DDF50},
    // Builds 6883-6899.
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
// CSceneBarnLightObject (analysis/scene-sandbox-6883/SHADOW_RE_NOTES.md §5).
constexpr std::uintptr_t kSceneBarnVtable = 0x61AF18;
constexpr std::size_t kSlotCreateBarn = 37;
constexpr std::size_t kSlotAttributes = 127;
constexpr std::size_t kSlotAttributeSync = 138;
constexpr unsigned char kSceneObjectBoundsPrologue[] = {
    0x48, 0x89, 0x7C, 0x24, 0x10, 0x55, 0x48, 0x8D, 0x6C,
    0x24, 0xA9, 0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00};
// Bodygroups (analysis/scene-sandbox-6883/stage19-appearance/RE_NOTES.md).
constexpr std::size_t kObjectMeshMaskByte = 0xAF;
constexpr std::size_t kAttributesMeshMask = 0x420;
constexpr unsigned char kMeshMaskGetterBytes[] = {
    0x0F, 0xB6, 0x87, 0xAF, 0x00, 0x00, 0x00, 0x84, 0xC0, 0x75, 0x1C, 0x48, 0x8B,
    0x87, 0xC0, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x09, 0x48, 0x8B, 0x80,
    0x20, 0x04, 0x00, 0x00, 0xEB, 0x07, 0x48, 0xC7, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF};
// Face morphs (build 6895, analysis/stage43-mrph-re/MRPH_RE_NOTES.md):
constexpr const char* kMeshSystemSha256s[] = {
    // Build 6905 (byte-identical flex alloc/count bodies at 0x266E5 / 0x39F60).
    "0901b78f9af5c66e3c60fb1d323fc4b41b91a34fd07ec2e44b7a6d1a9caa72cb",
    // Build 6899 (byte-identical flex alloc/count bodies at 0x266E5 / 0x39F60).
    "9f6f2e301ba15faf2e59503395dcd8d3324b7a21a7cf5d2eddea354a14314065",
    // Build 6897 (byte-identical flex alloc/count bodies at 0x266E5 / 0x39F60).
    "50b3729f152eb92847919ab1a426ea2301945dd1e6be61862f848132f0414a8d",
    // Build 6895.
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
// scenesystem flex_fetch1: FETCH1 reads one bounds-checked controller value.
constexpr unsigned char kSceneFlexFetch1Bytes[] = {
    0x83, 0xFF, 0x1F, 0x0F, 0x8F, 0x0E, 0x08, 0x00, 0x00, 0x48, 0x63, 0x46,
    0x04, 0x85, 0xC0, 0x0F, 0x88, 0x02, 0x08, 0x00, 0x00, 0x41, 0x3B, 0xC6,
    0x0F, 0x8D, 0xF9, 0x07, 0x00, 0x00, 0x49, 0x0F, 0xBF, 0x0C, 0x44, 0x85,
    0xC9, 0x0F, 0x88, 0xEC, 0x07, 0x00, 0x00, 0x41, 0x3B, 0xCF, 0x0F, 0x8D,
    0xE3, 0x07, 0x00, 0x00, 0x41, 0x8B, 0x4C, 0x8D, 0x00, 0xFF, 0xC7};
// scenesystem morph_set_count: a morph set's morph count.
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
    // Build 6890: the 6883 body relocated by exact masked whole-function match.
    {"404b84b60c7edbbb47ea93d042b78ab0f67e253b092cfa39e3073c02f2b9c28a", 0x04434000, 0x22D4D90,
     0, 0},
    // Build 6889: the 6883 body relocated by exact masked whole-function match.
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

// Engine entry points, resolved only after every gate passes.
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
    std::atomic<std::uint32_t> state{0};  // 0 empty, 1 pending, 2 ready, 3 failed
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
// A live CSceneAnimatableObject: its copied skeleton, the classifier output
// and the bone palette the runtime writes.
struct RigState {
    rig::Skeleton skeleton;
    // The bind skeleton with the bundled idle preset's locals swapped in,
    // built once at spawn (no lookup or I/O per pose); empty when the model
    // has no preset or it does not fit this skeleton.
    rig::Skeleton idle;
    // The preset's held accessories (a weapon or prop the skeleton hangs off
    // the root) re-parented onto the hand that carries them in the idle, so a
    // posed arm keeps its weapon. Idle pose only; the bind pose stays raw.
    std::vector<rig::Attachment> attach;
    std::vector<rig::BoneClass> classes;
    rig::RigMap map;
    std::vector<rig::Matrix3x4> matrices;
    // Bind-pose model-space rotation of every bone (cached once at load) so
    // update_rig can publish each bone's posed body orientation in world space.
    std::vector<rig::Quat> bind_model_rot;
    // Animation clips. `shape` is what the clip worker binds clips to (built
    // once at spawn); `clip_pose` carries the skeleton's names and parents and
    // receives each sampled frame in its bind_local, so a frame allocates
    // nothing. `applied` / `anchor` time the committed clip on the stage clock.
    std::shared_ptr<const clip_service::Shape> shape;
    rig::Skeleton clip_pose;
    std::shared_ptr<const clip_service::Prepared> prepared;
    rig::ClipRef applied{};
    double anchor = 0.0;
    // The frame on the palette, so a held (paused) frame is not re-solved.
    std::uint32_t shown_id = 0;
    double shown_time = -1.0;
    bool shown_in_place = false, shown_loop = false, shown_idle = false;
    bool animating = false;
    // The last solve previewed the Bind rest rig (Posed | Bind on Bind).
    bool bind_shown = false;
    // The last solve let a playing clip own the legs (Pin feet bypassed), so
    // a pause or stop re-solves and republishes RigInfo at once.
    bool clip_driving_legs = false;
    std::uint32_t solved_tick = ~0u;
    double info_at = -1.0;
    // The model's bone constraints (twist and helper bones that follow their
    // drivers), bound on the clip worker at spawn; null until they land (the
    // plain FK pose shows meanwhile) and for a model without any. `twist`
    // keeps each twist continuous while one clip plays forward; a still pose
    // always solves fresh, so it looks the same every time it is loaded.
    std::shared_ptr<const rig::ConstraintRig> constraints;
    bool constraints_pending = false;
    rig::TwistHistory twist;
    std::uint32_t twist_clip = 0;
    double twist_time = -1.0;
    bool twist_idle = false;
    bool twist_from_timeline = false;
    std::uint32_t twist_revision = 0;
    // Secondary motion (coat, hair, chains): the detected chains, rebuilt
    // once the constraints land so no constraint slave is ever simulated,
    // and the live simulation. `cloth_at` is the wall time of the last step;
    // `cloth_clip` / `cloth_time` / `cloth_idle` detect a cut.
    std::shared_ptr<const rig::ClothRig> cloth;
    // The model's FE cloth description (body shapes, rods, control offsets),
    // read with the constraints; null until then and for a model without one.
    std::shared_ptr<const rig::ClothFeModel> cloth_fe;
    rig::ClothState cloth_state;
    double cloth_at = -1.0;
    // The shot clock of the last step while a camera path plays, so a
    // fixed-step export steps the drape by exactly one frame per frame and
    // every pass of a take starts from the same snapped rest.
    double cloth_shot_time = -1.0;
    bool cloth_from_shot = false;
    double cloth_anim_time = -1.0;
    bool cloth_from_anim = false;
    std::uint32_t cloth_tick = ~0u;
    std::uint32_t cloth_clip = 0;
    double cloth_time = -1.0;
    bool cloth_idle = false;
    // The last solve carried pose edits (quick pose, bones, hands / face /
    // extras or limb IK): a Reset back to none snaps the drape to rest.
    bool cloth_posed = false;
    bool cloth_from_timeline = false;
    std::uint32_t cloth_revision = 0;
    bool cloth_live = false;  // the last solve applied the pass
    // Hands, face and extras: the bones this skeleton offers for each
    // control (mapped once at spawn), the scratch skeleton a preset hand or
    // a Smile / Brows shift poses on, and the camera Look at camera last aimed
    // at (re-solved when the camera moves).
    rig::ExpressionRig expressions;
    rig::Skeleton shaped;
    // Limb IK: the four two-bone chains (mapped once at spawn) and the scratch
    // skeleton a pelvis offset moves.
    rig::IkRig ik;
    rig::Skeleton lifted;
    // Bodygroups: the model's mesh groups once the worker read them, the
    // mask the engine gave the object at spawn (the model default) and the
    // mask Dolly last wrote (`mesh_written` false: never touched).
    std::shared_ptr<const rig::MeshGroups> mesh;
    // Face morphs: the model's flex controllers mapped to the face channels
    // (empty without FACS controllers or on an unreviewed build) and the raw
    // values last written to the object (`morph_written` false: the engine's
    // zeroes still stand).
    rig::MorphRig morph_rig;
    std::vector<float> morph_weights;
    std::vector<float> morph_scratch;
    bool morph_written = false;
    bool mesh_pending = false;
    bool mesh_spawn_valid = false;
    std::uint64_t mesh_spawn = ~0ull;
    bool mesh_written = false;
    std::uint64_t mesh_applied = 0;
    // World frame of each attach point (rig::AttachPoint) on the last solve,
    // bit per point that resolved: what attached props ride on.
    rig::BoneTransform attach_frames[rig::kAttachPointCount]{};
    std::uint32_t attach_valid = 0;
    // The model's muzzle sockets (bound by the worker with the constraints)
    // and their world frames on the last solve: Stage FX muzzle anchors.
    rig::BoundMuzzle muzzles[rig::kMuzzleCount]{};
    rig::BoneTransform muzzle_frames[rig::kMuzzleCount]{};
    std::uint32_t muzzle_valid = 0;
    std::uint32_t muzzle_authored = 0;
    // Every bone's world frame on the last solve (props on any bone).
    std::vector<rig::BoneTransform> world_frames;
    double look_camera[3]{};
    bool look_live = false;
    // Animation timeline: the two sampled strips of a crossfade (blended into
    // clip_pose) and the timeline time / revision the palette last showed.
    std::vector<rig::BoneTransform> fade_a, fade_b;
    double anim_shown = -1.0;
    std::uint32_t anim_shown_revision = 0;
    bool anim_shown_idle = false;
    double anim_solved = -1.0;
    std::uint32_t anim_solved_revision = 0;
    bool anim_had_timeline = false;
    bool has_idle() const noexcept { return idle.size() == skeleton.size() && idle.size(); }
};
// `object` is the prop, the CreateLightObject light, or the first frustum of a
// barn light; `barn` holds every frustum of a barn light (up to six).
struct Owned {
    LiveItem state{};
    void* object = nullptr;
    std::shared_ptr<RigState> rig;
    std::array<void*, scene_sandbox::kMaxBarnFrusta> barn{};
    std::uint32_t barn_count = 0;
    // The prop's CShadowDecalSceneObject (Citadel drop shadow), or null.
    void* drop_shadow = nullptr;
    // Last applied effective visibility for an attached prop (-1 = uninitialized).
    std::int8_t attached_visible = -1;
    // Debounced post-drag shadow-atlas respawn state for moved shadowed lights.
    scene_sandbox::ShadowRefreshState shadow_refresh{};
};

enum class LoadState : std::uint32_t { Empty = 0, Pending = 1, Ready = 2, Failed = 3 };

// Configuration and state.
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

// Verified modules and entry points.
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
// Barn lights are optional: without every reviewed entry point, spot, omni and
// barn rows keep the CreateLightObject path.
CreateBarnFn gCreateBarn = nullptr;
AttributesFn gAttributes = nullptr;
// Bodygroups: GetOrCreateAttributes plus both pinned mask bodies.
AttributesFn gMeshMaskAttributes = nullptr;
bool gMeshMaskReady = false;
// Face morphs: meshsystem's hash and every pinned flex body matched.
bool gMorphReady = false;
std::atomic<std::uint32_t> gAttachedProps{0};
AttributeSyncFn gAttributeSync = nullptr;
ObjectBoundsFn gObjectBounds = nullptr;
bool gBarnReady = false;
// Citadel drop shadows: only on a client whose hash, image size and entry
// bytes match a reviewed row.
DropUpdateFn gDropUpdate = nullptr;
DropDestroyFn gDropDestroy = nullptr;
std::atomic<std::uint32_t> gDropShadows{0};

// Game-thread reconcile state. `Owned` adds the engine handle to the pure
// LiveItem; the reconciler receives a compact copy of the pure part only.
std::array<Owned, scene_sandbox::kMaxItems> gLive{};
std::array<LiveItem, scene_sandbox::kMaxItems> gReconcileInput{};
std::size_t gLiveCount = 0;
std::uint32_t gAppliedSequence = 0;
std::uint32_t gAppliedLoadRevision = 0;
std::uint32_t gHandlesGeneration = 0;

// Live gizmo preview supplied by the overlay. It is merged into a private copy
// of the desired list on the game thread, so the published block (and its
// sequence) is never mutated and a dropped overlay frame costs nothing.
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
// Live rotate-ring preview of one bone (guarded by gDragMutex like gDrag). The
// game thread copies it once per tick into gBoneDragLive, which solve_rig reads.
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
// The character last solved with a ring override, so a release re-solves it.
std::uint32_t gBoneDragSolvedUid = 0;
// Live drag of one IK limb's viewport handle (guarded by gDragMutex like the
// others). The game thread copies it once per tick into gIkDragLive.
struct IkDragOverride {
    bool active = false;
    std::uint32_t uid = 0;
    rig::Limb limb = rig::Limb::ArmL;
    float target[3]{};
    float roll = 0.0f;
    // A modal pelvis move instead of a limb target.
    bool pelvis = false;
    float pelvis_z = 0.0f;
};
IkDragOverride gIkDrag;
std::uint64_t gIkDragRevision = 0;
std::uint64_t gAppliedIkDragRevision = 0;
IkDragOverride gIkDragLive;
std::uint32_t gIkDragSolvedUid = 0;
// Live clip preview (hover or scrub) of one character, guarded by gDragMutex
// like the drag overrides. The game thread copies it once per tick into
// gClipPreviewLive; a hover preview starts its own clock when it begins.
struct ClipPreview {
    bool active = false;
    std::uint32_t uid = 0;
    std::uint32_t id = 0;
    float time = -1.0f;  // < 0: play from the start, looping
    std::int8_t in_place = -1;  // -1 the committed clip's In place, else 0 / 1
};
ClipPreview gClipPreview;
std::uint64_t gClipPreviewRevision = 0;
ClipPreview gClipPreviewLive;
double gClipPreviewStart = 0.0;
// Scene drawer tile drag preview. The overlay's request (guarded by
// gPreviewMutex) and the game thread's single preview object, kept apart
// from gLive: it is never a placed row, so it never reaches the reconciler,
// the counts, Undo or the sound block.
struct DragPreviewRequest {
    bool active = false;
    bool hold = false;  // the drop: keep in place until the placed row spawns
    bool character = false;
    char model[scene_sandbox::kModelBytes]{};  // normalized source path
    char wire[scene_sandbox::kModelBytes]{};   // as given (idle preset lookup)
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    std::uint32_t stamp = 0;  // gTicks of the last set
};
std::mutex gPreviewMutex;
DragPreviewRequest gPreviewRequest;
std::uint64_t gPreviewRevision = 0;
// Game thread only (and the teardown paths that own gLock).
struct DragPreviewLive {
    void* object = nullptr;
    void* world = nullptr;
    char model[scene_sandbox::kModelBytes]{};
    bool character = false;
    bool failed = false;  // the model failed: wait for another model
    bool posed = false;   // an animatable showing the idle pose
    bool holding = false;
    double hold_until = 0.0;
    std::uint32_t hold_baseline_uid = 0;
    float position[3]{};
    float angles[3]{};
    float scale = 1.0f;
    std::vector<rig::BoneTransform> model_space;  // idle pose, model space
    std::vector<rig::Matrix3x4> matrices;         // world palette scratch
};
DragPreviewLive gDragPreview;
std::atomic<std::uint32_t> gPreviewShown{0};
std::atomic<std::uint32_t> gPreviewPosed{0};
constexpr double kPreviewHoldSeconds = 0.5;
// An overlay that stops refreshing a held tile (it stopped drawing: a hidden
// panel, Flight) leaves no preview behind.
constexpr std::uint32_t kPreviewStaleTicks = 90;
// A placed row this close to the dropped preview (units) has taken over.
constexpr float kPreviewHandoffReach = 48.0f;
// The stage clock clips play on: replay time while the replay moves (so a
// recording keeps clips in step with the footage), else the wall clock.
std::atomic<double> gReplayTime{0.0};
std::atomic<bool> gReplayMoving{false};
std::atomic<std::uint32_t> gReplayStamp{0};
double gStageTime = 0.0;
double gLastWall = -1.0;
// The Stage timescale the wall clock runs at (set_stage_timescale).
std::atomic<double> gStageTimescale{1.0};
double gLastReplay = -1.0;
double gLastShot = -1.0;
// What each character's clip showed on the last tick, and Freeze to pose.
std::mutex gClipMutex;
std::array<ClipStatus, scene_sandbox::kMaxItems> gClipStatus{};
std::atomic<std::uint32_t> gFreezeUid{0};
std::uint32_t gFreezeReadyUid = 0;
std::vector<rig::BoneOverride> gFreezeBones;
// Cloth Reset from the drawer: the uid whose drape snaps to rest next tick.
std::atomic<std::uint32_t> gClothResetUid{0};
// The main view's camera (set_view_camera), for Look at camera. A torn read
// across the three values is one frame of a moving camera; it is never used
// once it is older than kViewCameraTicks.
std::atomic<double> gViewCamera[3]{};
std::atomic<double> gViewCameraAngles[3]{};
std::atomic<bool> gViewCameraAnglesSet{false};
std::atomic<std::uint64_t> gViewCameraRevision{0};
std::uint64_t gAppliedCamLightRevision = 0;
std::atomic<std::uint32_t> gViewCameraStamp{0};
std::atomic<bool> gViewCameraSet{false};
constexpr std::uint32_t kViewCameraTicks = 30;
// How far the camera moves before a looking character re-solves (units).
constexpr double kLookResolve = 0.05;
// A hero's eye height over its origin (world units at scale 1) when Look at
// aims at an unposed character with no head socket solved yet.
constexpr double kLookHeadHeight = 66.0;

// Model cache slots (async manifests via ResourceSystem013 slot 22/25).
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
// The shot's speed curve (gain 1) for the Anim dock's Play; guarded by gAnimMutex.
std::shared_ptr<const speed_curve::Map> gAnimSpeedCurve;
std::atomic<std::uint32_t> gAnimRevision{0};
std::uint32_t gAppliedAnimRevision = 0;
std::shared_ptr<const anim::Timeline> gAnim;
bool gAnimPlaying = false;     // the dock's Play (guarded)
// Game thread: the Anim clock advances this tick (Play, a moving replay or a
// running shot; never a scrub or a paused playhead). A timeline clip then
// counts as playing for Pin feet.
bool gAnimClockMoving = false;
bool gAnimScrubbingLive = false;
// Play just started (guarded): the game thread rewinds a timeline that does
// not loop and rests at its end before its next step.
bool gAnimRestart = false;
bool gAnimLoopRangeActive = false; // custom [in, out] loop range on ruler (guarded)
double gAnimLoopStart = 0.0;       // guarded
double gAnimLoopEnd = 0.0;         // guarded
bool gAnimScrubbing = false;   // a live playhead drag or collab mirror (guarded)
bool gAnimScrubFx = true;      // false while collab mirrors a paused peer (guarded)
double gAnimScrubTime = 0.0;   // guarded
double gAnimScrubDuration = 0.0; // >0 while Collab mirrors a longer peer timeline (guarded)
AnimClock gAnimClockOut{};     // guarded
// Game thread: the timeline time this tick and the publication whose
// playhead it last adopted.
double gAnimTime = 0.0;
double gAnimShownTime = -1.0;
std::uint32_t gAnimMovesRevision = 0;
std::uint32_t gAnimAdopted = 0;
// The playhead and seek epoch of the publication last adopted: a later
// publication that keeps both (a selection, pose or strip edit) must not pull
// a moving clock back, while an explicit seek or shot switch bumps the epoch.
double gAnimAdoptedPlayhead = 0.0;
std::uint32_t gAnimAdoptedEpoch = 0;
bool gAnimMoves = false;  // the last reconcile applied move keys
// The shot clock: shot seconds while a camera path plays (and records), so a
// capture shows the timeline frame-accurately from the shot start.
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
// Game thread: this tick's clocks for secondary motion (cloth). A live shot
// steps the drape by shot seconds, a moving replay by replay seconds; only
// paused interactive editing falls back to the wall clock.
struct ClothClock {
    bool shot_live = false;
    double shot = -1.0;
    bool moving = false;
    double replay = 0.0;
    double timescale = 1.0;  // the Stage timescale for wall-clock steps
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

// Delete a prop's drop-shadow decal through the client, which first clears
// the owner's bit 56 and republishes it. The slot is cleared even if the
// engine call faults, so a decal pointer never outlives this call.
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

// Owner origin height and the ground argument for its decal (the base of a
// model whose origin is not at its feet, else the client's prop FLT_MAX).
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
        // Same matrix, new silhouette (a pose edit): invalidate the cached
        // matrix hash so the update re-fits the box and re-renders the tile.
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
            // UpdateDropShadow fits box1 from static bind bounds around the
            // spawn origin. For rigged characters whose posed bones reach past
            // that box (lunges, IK, root-motion clips), widen box1 XY and the
            // decal's scene bounds so the street shadow never clips on a box edge.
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

// Delete every engine object a row owns (all barn frusta, or the single
// prop/light object) and forget the handles. The decal goes first because
// it points at the prop.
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

// Delete the tile drag preview object (unless its world already freed it) and
// forget it. The overlay's request stays: a held tile respawns it next tick.
void destroy_drag_preview(bool objects_invalid) noexcept {
    if (gDragPreview.object && !objects_invalid)
        delete_object(gDragPreview.object);
    gDragPreview = DragPreviewLive{};
    gPreviewShown.store(0, std::memory_order_relaxed);
    gPreviewPosed.store(0, std::memory_order_relaxed);
}

// CSceneWorld vtable slot 1 (0x14CC00) detour: drop every Dolly handle that
// belongs to the dying world before the engine frees it.
void __fastcall destroy_hook(void* world) {
    if (gReady.load(std::memory_order_acquire) && world &&
        world == gWorld.load(std::memory_order_acquire)) {
        bool locked = !gLock.test_and_set(std::memory_order_acquire);
        if (locked) {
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
    const auto handle = scene_sandbox::owner_handle(
        item, gPlayerHandle.load(std::memory_order_relaxed));
    auto* slot = reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(object) +
                                                  kObjectOwner);
    *slot = handle;
    gLastOwnerHandle.store(*slot, std::memory_order_relaxed);
}

void apply_visibility(void* object, const Item& item) noexcept {
    auto* bytes = static_cast<unsigned char*>(object);
    const bool visible = item.visible();
    if (visible)
        bytes[kObjectRenderByte] &= std::uint8_t(0xFFu ^ kObjectRenderHiddenBit);
    else
        bytes[kObjectRenderByte] |= std::uint8_t(kObjectRenderHiddenBit);
    if (item.is_light) {
        // +0x74 stays the dynamic shadow channel (0xFF): any other value is a
        // baked channel that still allocates a shadow map. Hidden lights stop
        // contributing through +0x78..+0x7A and release their shadow (+0x3D).
        const bool shadows = visible && item.cast_shadows();
        bytes[kObjectLightDesc + scene_sandbox::kLightDescShadowChannel] =
            scene_sandbox::kLightShadowChannelDynamic;
        bytes[kObjectLightDesc + kLightDescCastShadows] = shadows ? 1 : 0;
        bytes[kObjectLightCastShadows] = shadows ? 1 : 0;
        bytes[kObjectLightDesc + 0x78] = visible ? 1 : 0;
        bytes[kObjectLightDesc + 0x79] = visible ? 1 : 0;
        bytes[kObjectLightDesc + 0x7A] = visible ? 1 : 0;
        return;
    }
    // Props: the render byte alone is ignored for model objects; object flag
    // bit 1 is the draw switch every view honours (and the client deletes a
    // hidden owner's drop-shadow decal).
    auto* object_flags = reinterpret_cast<std::uint64_t*>(bytes + kObjectFlags);
    *object_flags = scene_sandbox::apply_object_visible_flag(*object_flags, visible);
    // Bit 38 of the type flags is the shadow-caster bit the client's
    // EF_NOSHADOW sync toggles; SyncSceneObjectFlags (slot 141) publishes it.
    auto* type_flags = reinterpret_cast<std::uint64_t*>(bytes + kObjectTypeFlags);
    *type_flags = scene_sandbox::apply_prop_shadow_flag(*type_flags, item.cast_shadows());
}

void sync_flags(void* object, const Item& item) noexcept {
    write_owner(object, item);
    apply_visibility(object, item);
    if (gSyncFlags)
        gSyncFlags(gScene, object);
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

void remove_owned(std::size_t index) noexcept {
    if (index >= gLiveCount)
        return;
    if (gLive[index].rig)
        erase_rig_info(gLive[index].state.uid);
    for (std::size_t position = index; position + 1 < gLiveCount; ++position)
        gLive[position] = gLive[position + 1];
    gLive[--gLiveCount] = Owned{};
}

// `rig_state` is a pointer so callers that hold SEH frames (create_item) never
// construct a shared_ptr temporary.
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
}

void drop_all(bool objects_invalid) noexcept {
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        if (!objects_invalid)
            delete_engine_objects(gLive[index]);
        gLive[index] = Owned{};
    }
    gLiveCount = 0;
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
    if (const auto desired = gDesired) {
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
        // Retry a previously failed non-fallback model after a short cooldown
        // so transient Stage streaming stalls never permanently leave empty space.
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
    // Enqueue a non-blocking async manifest into CResourceSystem's own
    // streaming queue (slot 22, blocking = 0) so engine worker + render
    // threads stream the VMDL without blocking the frame.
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
                // Nudge Source 2's streaming queue on retry with immediate=1
                // while staying non-blocking (blocking=0) to avoid render-thread stalls.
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
    // MeshSystem001 has no documented static singleton; the export is the only
    // supported acquisition path.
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
    // Barn lights need three more exact scene slots and the reviewed bounds
    // refresh body; scenesystem alone is enough, no client code is called.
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
    // Bodygroups are optional too: the exact attributes slot and both mask
    // bodies, or the toggles stay off.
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
    // Face morphs are optional: every pinned flex body first, then the
    // meshsystem hash (one read of the file), or the morphs stay off.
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
    // The client normalizer is optional: hashing client.dll is only worth it
    // when the image size already matches a reviewed row, and the pure fallback
    // covers any other build without weakening the module gate above.
    gNormalize = nullptr;
    gDropUpdate = nullptr;
    gDropDestroy = nullptr;
    const std::uint32_t client_size = module_image_size(client);
    for (const auto& row : kClientNormalizers) {
        if (client_size != row.image_size || !hash_matches(client, row.hash))
            continue;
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

// ----- riggable characters -------------------------------------------------

// Raw ModelSkeletonData_t view, read under SEH. Every vector must report the
// same bone count and a non-null data pointer before anything is copied.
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

// Copy the raw arrays into caller-owned buffers (POD only, so SEH is legal).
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

// One model flex controller read under SEH (POD out-params only): a readable
// NUL-terminated printable ASCII name shorter than kFlexNameBytes and the
// stored range (the caller checks it).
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

// The model's flex controllers mapped to the face channels; an empty rig on
// an unreviewed build, a model without controllers or any unreadable entry.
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

// The object's flex value vector is the one meshsystem sized for `count`
// controllers.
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

// Turn a character's morphs off (an object that does not hold the vector
// the model's controllers promise): the jaw bone opens again.
void drop_morphs(RigState& state) noexcept {
    state.morph_rig = rig::MorphRig{};
    state.morph_weights.clear();
    state.morph_written = false;
    state.expressions.morph_jaw = false;
}

// The model's skeleton when it is a posable character, else null.
// `model_path` (the published models/.../*.vmdl_c) picks the hero's face
// calibration.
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
        // Face morphs (Billy, Victor, Rem): the jawOpen morph opens the
        // mouth, so the jaw bone keeps only Jaw side.
        state->morph_rig = load_morph_rig(model);
        state->expressions.morph_jaw = state->morph_rig.has_jaw();
        state->ik = rig::build_ik_rig(skeleton, state->map);
        state->matrices.resize(count);
        std::vector<rig::BoneTransform> bind_model;
        if (rig::solve_model(skeleton, {}, {}, bind_model) && bind_model.size() == count) {
            state->bind_model_rot.resize(count);
            for (std::size_t bone = 0; bone < count; ++bone)
                state->bind_model_rot[bone] = rig::quat_normalize(bind_model[bone].rotation);
        }
        return state;
    } catch (...) {
        return {};
    }
}

// The animatable object's palette must still be the one meshsystem sized for
// this skeleton before any write.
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

// The culling box slot 28 last stored for `object` (the bind mesh box right
// after refresh_bounds).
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

// Raised arms, held weapons and striding legs reach past the bind mesh box the
// engine culls with: grow it to the posed bones (padded, scaled) so a
// character near the screen edge never loses a limb. Never shrinks the mesh
// box; an unreadable or implausible box leaves the engine's own in place.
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

// The pose a character shows: its published DLYRIG01 pose, with the
// timeline's interpolated pose keys in place of its pose layers (quick
// controls, bone overrides, hands / face / extras, limb IK) when it has any.
// Keyed cloth settings (pose keys with a cloth row) replace the published
// cloth. The base preset, bodygroups and attachment stay the published ones.
const rig::Pose* shown_pose(std::uint32_t uid, rig::Pose& keyed) noexcept {
    const rig::Pose* published = gAppliedPose ? gAppliedPose->find(uid) : nullptr;
    if (!gAnim || !gAnim->has_poses(uid))
        return published;
    try {
        rig::Pose sampled;
        if (!anim::evaluate_pose(*gAnim, uid, gAnimTime, sampled))
            return published;
        keyed = published ? *published : rig::Pose{};
        keyed.controls = sampled.controls;
        keyed.bones = std::move(sampled.bones);
        keyed.details = sampled.details;
        keyed.ik = sampled.ik;
        keyed.root_pos = sampled.root_pos;
        keyed.root_rot = sampled.root_rot;
        rig::ClothSettings cloth;
        if (anim::evaluate_cloth(*gAnim, uid, gAnimTime, cloth))
            keyed.cloth = cloth;
        return &keyed;
    } catch (...) {
        return published;
    }
}

// The clip frame a character shows this tick: the base skeleton with the
// sampled locals and the carried accessories the clip keeps on their hands.
struct ClipFrame {
    bool active = false;
    bool changed = true;
    const rig::Skeleton* base = nullptr;
    const std::vector<rig::Attachment>* attach = nullptr;
    ClipStatus status{};
    // The clip and its unwrapped time (seconds; a loop keeps counting up), so
    // the twist history and cloth solver can tell a continuing clip from a cut
    // or a jump. Timeline crossfades stay continuous across dominant-strip flips.
    std::uint32_t id = 0;
    double time = 0.0;
    // The shown frame moves on its own clock (an unpaused clip, a live hover
    // preview, timeline strips under a moving Anim clock); false for a paused
    // clip, a scrub or a held frame.
    bool playing = false;
    // The shown frame moves the legs: a committed clip or hover preview, or a
    // timeline strip with a Full or Lower Body region. Upper Body, Arms and
    // Head strips leave Pin feet in force (anim::strip_drives_legs).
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

// Game thread (anim::chain_offset): the ground root motion the sampler shows
// for a strip of the character whose RigState is `context`.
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

// Game thread: the timeline's clip strips of one character at gAnimTime. One
// strip samples straight into clip_pose; two overlapping strips sample into
// the fade scratch and crossfade (positions lerp, rotations slerp). A strip
// still decoding on the worker leaves the other at full weight. Chained
// strips carry the ground travel of the strips before them (continuous root
// motion), and past the last strip its final frame holds.
void timeline_clip(RigState& state, const Item& item, const rig::Pose* pose,
                   ClipFrame& frame) noexcept {
    anim::ClipLayer layers[2];
    const std::size_t count = anim::clip_layers(*gAnim, item.uid, gAnimTime, layers);
    if (!count)
        return;
    std::shared_ptr<const clip_service::Prepared> prepared[2];
    bool ready[2]{};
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
            break;
        }
    }
    if (!ready[0] && !ready[1])
        return;
    const bool blend = count == 2 && ready[0] && ready[1];
    const std::size_t dominant =
        blend ? (layers[1].weight >= 0.5f ? 1 : 0) : (ready[0] ? 0 : 1);
    const bool idle = pose && pose->preset == rig::Preset::Idle && state.has_idle();
    const rig::Skeleton& base = idle ? state.idle : state.skeleton;
    const std::size_t bones = state.clip_pose.bind_local.size();
    frame.changed = !(state.animating && state.anim_shown == gAnimTime &&
                      state.anim_shown_revision == gAppliedAnimRevision &&
                      state.anim_shown_idle == idle && state.shown_id == 0);
    if (frame.changed) {
        bool settled = (count == 1 || blend);
        auto sample = [&](std::size_t i, rig::BoneTransform* out) {
            const anim::Strip& strip = *layers[i].strip;
            if (!vnmclip::sample_clip(*prepared[i]->clip, prepared[i]->binding, base,
                                      layers[i].clip_time, strip.loop, strip.in_place, out,
                                      bones))
                return false;
            // The chain's ground travel goes under the roots.
            anim::Planar offset;
            if (!anim::chain_offset(*gAnim, layers[i].index, &chain_motion, &state, offset))
                settled = false;
            if (offset.x != 0.0f || offset.y != 0.0f || offset.yaw != 0.0f) {
                const rig::BoneTransform shift = anim::planar_transform(offset);
                for (std::size_t bone = 0; bone < bones && bone < base.size(); ++bone)
                    if (bone >= base.parents.size() || base.parents[bone] < 0)
                        out[bone] = rig::concat(shift, out[bone]);
            }
            return true;
        };
        bool sampled = false;
        try {
            if (blend) {
                state.fade_a.resize(bones);
                state.fade_b.resize(bones);
                const anim::Strip& top_strip = *layers[1].strip;
                const bool masked_or_add =
                    top_strip.mask != anim::StripMask::Full || top_strip.additive ||
                    top_strip.weight < 0.995f;
                const rig::BoneClass* cls =
                    state.classes.size() == bones ? state.classes.data() : nullptr;
                const rig::BoneTransform* rest_ptr =
                    base.bind_local.size() == bones ? base.bind_local.data() : nullptr;
                sampled = sample(0, state.fade_a.data()) && sample(1, state.fade_b.data()) &&
                          (masked_or_add
                               ? anim::blend_frames_masked(
                                     state.fade_a.data(), state.fade_b.data(), rest_ptr, cls, bones,
                                     top_strip.mask, top_strip.additive,
                                     top_strip.weight * layers[1].weight,
                                     state.clip_pose.bind_local.data())
                               : anim::blend_frames(state.fade_a.data(), state.fade_b.data(), bones,
                                                    layers[1].weight,
                                                    state.clip_pose.bind_local.data()));
            } else {
                const anim::Strip& only = *layers[dominant].strip;
                const bool masked_or_add =
                    only.mask != anim::StripMask::Full || only.additive || only.weight < 0.995f;
                if (masked_or_add && base.bind_local.size() == bones) {
                    state.fade_b.resize(bones);
                    const rig::BoneClass* cls =
                        state.classes.size() == bones ? state.classes.data() : nullptr;
                    sampled = sample(dominant, state.fade_b.data()) &&
                              anim::blend_frames_masked(base.bind_local.data(), state.fade_b.data(),
                                                        base.bind_local.data(), cls, bones,
                                                        only.mask, only.additive, only.weight,
                                                        state.clip_pose.bind_local.data());
                } else {
                    sampled = sample(dominant, state.clip_pose.bind_local.data());
                }
            }
        } catch (...) {
            sampled = false;
        }
        if (!sampled) {
            frame.status.failed = true;
            return;
        }
        // shown_id 0 marks a timeline frame, so a committed clip resamples.
        state.shown_id = 0;
        state.shown_time = -1.0;
        // A chain whose earlier clips still decode resamples once they land.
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
        // The marker follows the mesh: each sampled layer's travel, blended
        // like the frame itself.
        float travel[2][2]{};
        for (std::size_t i = 0; i < count; ++i) {
            if (!ready[i] || (!blend && i != dominant))
                continue;
            const anim::Strip& layer = *layers[i].strip;
            anim::Planar offset;
            anim::chain_offset(*gAnim, layers[i].index, &chain_motion, &state, offset);
            const anim::Planar moved = anim::compose(
                offset, anim::planar_of(vnmclip::root_motion(*prepared[i]->clip, layers[i].clip_time,
                                                             layer.loop, layer.in_place)));
            travel[i][0] = moved.x;
            travel[i][1] = moved.y;
        }
        const float w = blend ? layers[1].weight : (dominant == 1 ? 1.0f : 0.0f);
        for (int axis = 0; axis < 2; ++axis) {
            const float v = travel[0][axis] + (travel[1][axis] - travel[0][axis]) * w;
            frame.travel[axis] = std::isfinite(v) ? v : 0.0f;
        }
    }
    if (state.prepared != prepared[dominant])
        state.prepared = prepared[dominant];
    frame.active = true;
    frame.base = &state.clip_pose;
    frame.attach = &shown.attach;
    frame.id = strip.clip_id;
    // Any sampled layer whose region reaches the legs owns the feet.
    frame.drives_legs = false;
    for (std::size_t i = 0; i < count; ++i)
        if (ready[i] && (blend || i == dominant) && anim::strip_drives_legs(layers[i].strip->mask))
            frame.drives_legs = true;
    frame.time = layers[dominant].clip_time;
    frame.from_timeline = true;
    frame.timeline_time = gAnimTime;
    frame.timeline_revision = gAppliedAnimRevision;
}

// Game thread. The evaluation stack: a live preview of this character wins,
// then its timeline clip strips, then its committed clip on the stage clock,
// else no clip (the Idle / Bind base). Quick controls, overrides (or the
// timeline's pose keys) and a ring drag layer on top in solve_rig.
// A clip still decoding on the worker leaves the base in place for a frame or
// two; nothing here reads the disk or decodes.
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
        // Timeline clip strips own this character's clip (its committed clip
        // waits); no strip under the playhead shows the base.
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

// Detect the character's secondary chains (bind skeleton, its classes and,
// once loaded, its constraint slaves and FE cloth description). Cheap: one
// pass over the names, a nearest-node search over the cloth sheet and, with
// FE, the body shapes bound to their bones and the coat's clearance measured
// in the bind and idle poses. Runs at spawn and once when the worker's read
// lands, never per frame. A model without any stays null.
void build_cloth(RigState& state) noexcept {
    try {
        const std::vector<char>* constrained =
            state.constraints && state.constraints->fits(state.skeleton)
                ? &state.constraints->constrained
                : nullptr;
        // The idle the coat rests in: its slack against the body there, so
        // a standing pose never pops.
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

// The scene wind for secondary motion: the shot weather when it is on, else
// a light breeze.
rig::ClothEnvironment cloth_wind() noexcept {
    weather::Settings settings;
    if (weather_runtime::panel_settings(settings))
        return rig::cloth_environment(settings.enabled(), settings.wind_direction,
                                      settings.wind_speed, settings.gusts);
    return rig::cloth_environment(false, 0.0f, 0.0f, 1.0f);
}

// Whether a drape still moves on its own (wind, settling) and so needs a
// solve every tick even with no clip playing.
bool cloth_ticking(const RigState& state, const rig::Pose* pose) noexcept {
    if (!state.cloth)
        return false;
    const rig::ClothSettings settings = pose ? pose->cloth : rig::ClothSettings{};
    if (!settings.enabled)
        return state.cloth_live;  // one more solve puts the plain pose back
    // A shot or Anim loop/scrub cut re-snaps the drape on its first frame.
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

// Game thread: picks up the character's bound constraints once the worker
// has them. True on the tick they arrive (the pose re-solves with them).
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

// Bodygroups landing from the worker: true once, when the drawer's view of
// the character should be republished.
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

// The twist history for this solve: kept while the same clip plays on from
// the previous frame, reset on any cut (another clip, a backward or long
// jump, a base change); none for a still pose.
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

// Freeze to pose for the character the overlay asked about: the frame it
// shows, solved without carriers so every bone keeps its own parent, as at
// most 64 overrides on its base preset. Carried accessories and their
// children never take a row (the base re-carries them). Constrained bones
// (twist and helper bones) take no row from the frame either: their
// constraints re-derive them from the frozen drivers, and a row would turn
// them a second time. Only the user's own turn on one is kept, which layers
// on top exactly as it does now.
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
    // Keep live Hands / Face / Extras controls from double-composing over frozen
    // clip bone rows: skip bones currently driven by active detail controls and
    // preserve only pre-existing user overrides on them (same rule as constraints).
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
        // Face and expression: the eyes, the lids that follow them, the jaw,
        // the tongue and every face bone the Face / FaceExpr controls (a
        // preset times its Strength plus the sliders) currently move.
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
        skip[i] = 1;  // its children keep their own rows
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

// The secondary pass of one solve: steps the drape by the wall time since
// the last solve (nothing within the same instant) and snaps it to rest on a
// cut (another clip, a jump in its time, a base change) or a drawer Reset.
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
    // A shot or Anim loop/scrub starting (or jumping back) snaps the drape to
    // rest whatever the character plays (a clip, pose or move keys, idle or
    // bind), so loops never whip cloth and every export pass starts identically.
    step.cut = rig::cloth_shot_cut(clock.shot_live, clock.shot, state.cloth_from_shot,
                              state.cloth_shot_time) ||
               anim_cut || !same_source || idle != state.cloth_idle ||
               (clip_id && (clip_time < state.cloth_time ||
                            clip_time - state.cloth_time > kLongestStep));
    // A pose Reset (edits gone) re-drapes from rest at once, even on a held
    // (paused) clip frame, instead of swinging back from the old pose.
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

// Game thread: the config the current reconcile applies (kept alive by
// gLookHold), through which a Look at target finds its object.
std::shared_ptr<const Config> gLookHold;
const Config* gLookConfig = nullptr;

void set_look_config(const std::shared_ptr<const Config>& hold, const Config* config) noexcept {
    gLookHold = hold;
    gLookConfig = hold ? config : nullptr;
}

// Where a character with Look at on aims (world units): the viewport camera,
// a placed object (a character's head socket on its last solve, else its
// origin lifted to head height for an unposed hero), or a world point. False
// when the target is unknown (the eyes then stay as posed).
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

// Whether a character with Look at on should re-solve: its target (the
// camera, an object or a point) moved since its last solve, or it appeared or
// went away.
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
    const rig::Pose* pose = shown_pose(item.uid, keyed);
    try {
        // Bind (Posed | Bind): preview the raw rest rig. No clip, quick
        // control, override, Root, limb IK, hands / face / extras or cloth is
        // applied, and none is cleared: Posed shows them all again. A
        // character with no pose at all (an unedited one in Bind sends no
        // row) previews Bind too. Decided before any live drag, so a stale
        // ring or IK drag can never turn the rest rig back into a pose.
        const bool bind_preview = rig::shows_bind(pose);
        state.bind_shown = bind_preview;
        if (bind_preview) {
            pose = nullptr;
            clip = nullptr;
            state.clip_driving_legs = false;
        }
        // A live rotate-ring drag replaces one bone's published angles for
        // this solve only; the published pose itself is never mutated.
        rig::Pose dragged;
        if (!bind_preview && gBoneDragLive.active && gBoneDragLive.uid == item.uid) {
            if (pose)
                dragged = *pose;
            dragged.set_bone(gBoneDragLive.key, {gBoneDragLive.angles[0], gBoneDragLive.angles[1],
                                                 gBoneDragLive.angles[2]});
            pose = &dragged;
        }
        // A live IK handle drag does the same for one limb's target.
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
            for (int axis = 0; axis < 3; ++axis)
                limb.target[axis] = gIkDragLive.target[axis];
            limb.roll = rig::quantize_ik_roll(gIkDragLive.roll);
            pose = &dragged;
        }
        // The idle preset is the base layer; a clip frame replaces it, and
        // the quick controls and bone overrides compose on top of either
        // exactly as they do on the bind pose. Held weapons stay on their
        // hands in Idle, and under a clip whenever it does not move them.
        const bool idle = pose && pose->preset == rig::Preset::Idle && state.has_idle();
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
        // The animator's Root moves the whole rig (bones, attach points,
        // muzzles, cloth, look and IK handles) on top of the object's world
        // transform; the placed object itself never moves. Clips never drive it.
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
        // Hands, face and extras: a preset hand starts from the bind fingers
        // and Smile / Brows shift the face bones, on a scratch copy of the
        // base; Look at aims at its target (the main view's camera by default).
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
                if (rig::apply_limb_ik(shown, attach, state.ik, pose->ik, deltas, state.lifted,
                                       &ik_report)) {
                    posed_on = &state.lifted;
                    ik_solved = true;
                }
            } else if (want_info) {
                rig::limb_report(shown, attach, state.ik, deltas, 0.0f, ik_report);
            }
        }
        // The model's constraints run on the FK pose (twist bones follow their
        // hands, helpers their drivers), then the user's own turns on those
        // bones layer on top. The rotate-ring frames come from the same solve.
        rig::TwistHistory* history = twist_history(state, clipped ? clip : nullptr, idle);
        rig::ConstrainedSolve constrained;
        if (!rig::solve_constrained(*posed_on, deltas, attach, state.constraints.get(), history,
                                    constrained, want_info) ||
            constrained.model.size() != state.matrices.size())
            return {};
        // Secondary motion last: coat, hair and chains drape over whatever
        // the FK and constraint passes produced (idle, hand pose or clip);
        // a bone the user turned by hand keeps its pose.
        if (bind_preview) {
            // The rest rig hangs no drape; Posed re-snaps it from rest.
            state.cloth_live = false;
            state.cloth_state = rig::ClothState{};
        } else {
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
        // Attach points after every pass (FK, IK, constraints, cloth): held
        // props follow exactly what the palette shows.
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
            // Bind shows the rest rig, not the pose: freezing it would replace
            // every saved edit and the clip with nothing. Refused (the drawer
            // greys the button); Posed freezes as usual.
            gFreezeUid.store(0, std::memory_order_release);
        } else if (gFreezeUid.load(std::memory_order_acquire) == item.uid) {
            // The frozen rows hold the clip frame, quick pose and overrides;
            // hands, face and extras stay live controls on top of them.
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
        // The drawer's mode (Posed | Bind) and whether the idle base shows.
        // `idle_available` says separately whether Posed stands on the idle base.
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
        // A model's FACS morphs light up the same face controls and presets.
        if (gMorphReady && state.morph_rig.usable())
            info->detail_features |= state.morph_rig.features;
        info->looking = state.look_live;
        info->ik_mask = state.ik.mask();
        info->ik_solved = ik_report.solved;
        std::memcpy(info->ik_fk_end, ik_report.fk_end, sizeof(info->ik_fk_end));
        std::memcpy(info->ik_natural_roll, ik_report.natural_roll, sizeof(info->ik_natural_roll));
        std::memcpy(info->ik_end, ik_report.end, sizeof(info->ik_end));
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
            // The clip's ground travel in world space (the object's turn and
            // scale applied): where the mesh actually stands.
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
        // The frames the viewport rotate rings turn about (pure math, bounded
        // by the skeleton; an unsolvable set just leaves the rings on the root).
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
    const rig::Pose* pose = shown_pose(item.uid, keyed);
    ClipFrame clip;
    // No pose at all is Bind too (an unedited character in Bind sends no row).
    const bool bind_preview = rig::shows_bind(pose);
    if (bind_preview) {
        // Bind previews the rest rig: the clip is left alone (its clock keeps
        // running, so Posed resumes it in place) and a shown rest rig is not
        // re-solved every tick.
        if (!force && state.bind_shown && !state.animating && !state.cloth_live) {
            state.anim_solved = gAnimTime;
            state.anim_solved_revision = gAppliedAnimRevision;
            return false;
        }
    } else {
        evaluate_clip(state, item, pose, clip);
    }
    state.anim_solved = gAnimTime;
    state.anim_solved_revision = gAppliedAnimRevision;
    state.anim_had_timeline = gAnim && (gAnim->has_strips(item.uid) || gAnim->has_poses(item.uid));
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
    write_morphs(owned.object, state, bind_preview ? nullptr : pose);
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

// Game thread, every tick: advance the stage clock, then re-solve each
// character whose clip moves (a playing clip, a hover or scrub preview, a
// clip that just stopped, or a pending freeze). The palette, the posed-limb
// bounds and the grounded drop shadow follow every new frame.
struct StageStep {
    double wall = 0.0;    // wall seconds since the last tick (<= 0.1), timescaled
    double replay = 0.0;  // replay seconds while the replay moves
    bool moving = false;
    bool shot_live = false;
    double shot = -1.0;
    double timescale = 1.0;
};
StageStep advance_stage_clock() noexcept {
    StageStep result;
    const double wall = wall_seconds();
    // The Stage timescale slows or speeds the wall clock (single clips, Anim
    // Play); a moving replay or shot already carries its own speed.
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

// Game thread, every tick: adopt a new timeline and run its clock. A camera
// path playing (or recording) drives it with shot seconds; else a live scrub
// holds it; else a moving replay advances it by the replay's own step; else
// the dock's Play advances it on the wall clock; else it holds the playhead
// the editor last published.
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
        // Only a publication that moved the playhead or bumped its seek epoch
        // (or the first one) sets the clock; a selection, pose or strip edit
        // republishes the old playhead and epoch and keeps the moving clock.
        const bool adopt = anim::adopts_playhead(gAnimAdopted != 0, gAnimAdoptedPlayhead,
                                                 gAnimAdoptedEpoch, gAnim->playhead,
                                                 gAnim->playhead_epoch);
        gAnimAdopted = gAnim->sequence;
        gAnimAdoptedPlayhead = gAnim->playhead;
        gAnimAdoptedEpoch = gAnim->playhead_epoch;
        if (adopt && !shot_live && !scrubbing && !step.moving && !playing)
            gAnimTime = gAnim->playhead;
    }
    // Play and a moving replay loop (or stop) at the end of the longest
    // animation, not the duration's empty tail; a camera shot and a scrub keep
    // the whole duration.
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
            // Play at (or outside) the active loop span starts cleanly from eff_start.
            if (gAnim->loop && eff_start > 0.0) {
                if (gAnimTime < eff_start - 1e-3 || gAnimTime >= eff_end - 1e-3)
                    gAnimTime = eff_start;
            } else if (gAnimTime >= eff_end - 1e-3) {
                gAnimTime = 0.0;
            }
        }
        bool ended = false;
        // A speed curve: the wall step is output time, the clock moves by
        // the shot time it maps to.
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
        // An explicit jump (End == duration) keeps its place with Loop on.
        gAnimTime = anim::seek_time(gAnimTime, duration, gAnim->loop);
    }
    gAnimClockMoving = !scrubbing && (playing || shot_live || step.moving);
    gAnimScrubbingLive = scrubbing;
    publish_anim_clock(playing, scrubbing, scrub_fx, shot_live, step.moving);
}

// The dock's transport and scrub, dropped with no editor action (Escape, a
// session change, a world teardown, shutdown). Never touches ImGui.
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

// Apply every move key at gAnimTime onto `config` (position, angles, scale,
// visibility, and a light's intensity, color, radius and cones). True when
// any row changed.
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
            // A plume keys its density, color, radius, cone and jet speed.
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
            // Use live character anchor/socket/bone frames when the target is a live rig,
            // falling back to anatomical height offsets on its world frame.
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

void animate_clips(const Config& config) noexcept {
    const std::uint32_t tick = gTicks.load(std::memory_order_relaxed);
    const std::uint32_t freeze = gFreezeUid.load(std::memory_order_acquire);
    for (std::size_t index = 0; index < gLiveCount; ++index) {
        Owned& owned = gLive[index];
        if (!owned.rig || !owned.object)
            continue;
        RigState& state = *owned.rig;
        const std::uint32_t uid = owned.state.uid;
        rig::Pose keyed;
        const rig::Pose* pose = shown_pose(uid, keyed);
        const bool timeline = gAnim && (gAnim->has_strips(uid) || gAnim->has_poses(uid));
        const bool timeline_moved =
            (!timeline && state.anim_had_timeline) ||
            (timeline && (state.anim_solved != gAnimTime ||
                          state.anim_solved_revision != gAppliedAnimRevision));
        // Constraints landing from the worker re-solve a still pose once.
        const bool constraints_arrived = poll_constraints(state);
        const bool arrived = poll_mesh_groups(state) || constraints_arrived;
        const bool wants =
            timeline_moved || (pose && pose->clip.active()) ||
            (gClipPreviewLive.active && gClipPreviewLive.uid == uid) || state.animating ||
            freeze == uid || arrived || cloth_ticking(state, pose) ||
            gClothResetUid.load(std::memory_order_acquire) == uid || look_moved(state, pose, uid);
        if (!wants || (state.solved_tick == tick && !arrived))
            continue;
        const Item* item = config.find(uid);
        if (!item)
            continue;
        if (apply_rig_pose(owned, *item, freeze == uid || arrived || timeline_moved))
            sync_drop_shadow(owned, *item, true);
    }
}

// ----- bodygroups and attached props ---------------------------------------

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

// Bring one character's mask in line with its pose: the picked mask, or
// back to the spawn mask once the pick is reset. An untouched character is
// never written.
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

// Write a prop's world matrix when it moved; true when it did.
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

// Track 1A: Parent Anything to Anything (full scene hierarchy).
// Resolves props, lights (CreateLightObject + Barn), plumes and rigs attached
// to any parent object or character socket/bone, in topological parent-first
// order with cycle protection (up to depth 8). Runs after every solve of the tick.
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
    // Multi-pass topological resolution (up to 8 levels deep) with cycle guard.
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
            // Cycle guard: never attach to self, and wait if parent is itself attached & unsolved.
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

// ----- Onion-skin ghosts ------------------------------------------------------------
// The overlay names a character; the tick picks its ghost targets
// (blocking::ghost_targets: Pose keys, else Move keys, else the clip either
// side of the playhead), solves them only when a target, the timeline, the
// character or its published pose change (or a clip strip is still decoding),
// and publishes them under gOnionMutex.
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

// The character's timeline clip strips at `time` as a skeleton (the clip
// pose's names and parents with the sampled locals, the chain's ground travel
// under the roots) and the accessories that clip keeps on its hands, sampled
// like timeline_clip without touching the live frame. False with no strip
// there or no clip decoded yet; `settled` false while one still decodes.
bool ghost_clip_base(const RigState& state, const Item& item, bool idle, double time,
                     rig::Skeleton& out, std::vector<rig::Attachment>& attach, bool& settled) {
    if (!gAnim || !gAnim->has_strips(item.uid) || !state.shape ||
        state.clip_pose.size() != state.skeleton.size())
        return false;
    anim::ClipLayer layers[2];
    const std::size_t count = anim::clip_layers(*gAnim, item.uid, time, layers);
    if (!count)
        return false;
    std::shared_ptr<const clip_service::Prepared> prepared[2];
    bool ready[2]{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto loaded =
            clip_service::prepared(state.shape, layers[i].strip->clip_id, prepared[i]);
        if (loaded == clip_service::State::Loading)
            settled = false;
        ready[i] = loaded == clip_service::State::Ready && prepared[i] && prepared[i]->clip;
    }
    if (!ready[0] && !ready[1])
        return false;
    const bool blend = count == 2 && ready[0] && ready[1];
    const std::size_t dominant =
        blend ? (layers[1].weight >= 0.5f ? 1 : 0) : (ready[0] ? 0 : 1);
    const rig::Skeleton& base = idle ? state.idle : state.skeleton;
    const std::size_t bones = state.clip_pose.bind_local.size();
    auto sample = [&](std::size_t i, rig::BoneTransform* frame) {
        const anim::Strip& strip = *layers[i].strip;
        if (!vnmclip::sample_clip(*prepared[i]->clip, prepared[i]->binding, base,
                                  layers[i].clip_time, strip.loop, strip.in_place, frame, bones))
            return false;
        anim::Planar offset;
        if (!anim::chain_offset(*gAnim, layers[i].index, &chain_motion,
                                const_cast<RigState*>(&state), offset))
            settled = false;
        if (offset.x != 0.0f || offset.y != 0.0f || offset.yaw != 0.0f) {
            const rig::BoneTransform shift = anim::planar_transform(offset);
            for (std::size_t bone = 0; bone < bones && bone < base.size(); ++bone)
                if (bone >= base.parents.size() || base.parents[bone] < 0)
                    frame[bone] = rig::concat(shift, frame[bone]);
        }
        return true;
    };
    out = state.clip_pose;
    bool sampled = false;
    if (blend) {
        std::vector<rig::BoneTransform> a(bones), b(bones);
        sampled = sample(0, a.data()) && sample(1, b.data()) &&
                  anim::blend_frames(a.data(), b.data(), bones, layers[1].weight,
                                     out.bind_local.data());
    } else {
        sampled = sample(dominant, out.bind_local.data());
    }
    if (!sampled)
        return false;
    attach = prepared[dominant]->attach;
    return true;
}

// One ghost: the character as it shows at `time`. The Move track places the
// root (the placed transform without move keys); its clip strips there are
// the base (else Idle / Bind); the pose layers come from `key` (a Pose key
// ghost), else the pose track at `time`, else the published pose, and solve
// FK (with limb IK) on that base.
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
    // Bind previews the rest rig: no ghost (no published pose is Bind too).
    if (rig::shows_bind(published))
        return false;
    rig::Pose pose = *published;
    rig::Pose sampled;
    const rig::Pose* layers = key ? &key->pose : nullptr;
    if (!layers && gAnim && gAnim->has_poses(item.uid) &&
        anim::evaluate_pose(*gAnim, item.uid, time, sampled))
        layers = &sampled;
    if (layers) {
        pose.controls = layers->controls;
        pose.bones = layers->bones;
        pose.details = layers->details;
        pose.ik = layers->ik;
        pose.root_pos = layers->root_pos;
        pose.root_rot = layers->root_rot;
    }
    const bool idle = pose.preset == rig::Preset::Idle && state.has_idle();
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
    // The ghost stands where the pose would: the animator's Root (keyed or
    // published) on top of the object, exactly as solve_rig places the rig.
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
    // Bind previews the rest rig: no onion-skin ghosts until Posed returns.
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
        // A clip still decoding solves again next tick (shown meanwhile on
        // the base, so the ghosts never blink out).
        gOnionCache = settled ? want : OnionCache{};
        gOnionCache.published = true;
    } catch (...) {
        publish_onion(nullptr);
        gOnionCache = OnionCache{};
    }
}


// The tick's last pass: bodygroups, then held props on their bones, then the
// onion-skin ghosts.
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

// Spawn one resolved prop model. No SEH here (it owns a shared_ptr); every
// engine call goes through the SEH-guarded helpers above.
void create_prop(const Item& item, void* model, const scene_sandbox::Transform& transform,
                 void* world) noexcept {
    // A rig row whose model carries a posable character skeleton becomes a
    // CSceneAnimatableObject; anything else stays the reviewed static
    // CSceneObject path.
    std::shared_ptr<RigState> rig_state;
    if (item.rig())
        rig_state = load_rig(model_data(model), item.wire_model);
    if (rig_state) {
        // Bundled idle preset (compiled table, O(log n) lookup by model path):
        // resolved once here, never on a pose update.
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
        // What the clip worker binds clips to, built once here.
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
        // Secondary chains, rebuilt without constraint slaves once the
        // constraints land.
        build_cloth(*rig_state);
        // Queue the model's bone constraints on the worker (one read per
        // model); the first solves below run without them until they land.
        // DOLLY_RIG_CONSTRAINTS=0 leaves them off (A/B comparisons).
        if (rig_state->shape && constraints_enabled()) {
            rig_state->constraints_pending = true;
            poll_constraints(*rig_state);
        }
        // And its bodygroups (one read per model path).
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

// ----- barn lights (CSceneBarnLightObject) ---------------------------------

void* create_barn_object(const unsigned char* desc, void* world) noexcept {
    __try {
        void* object = gCreateBarn(gScene, desc, world);
        if (object && *reinterpret_cast<std::uintptr_t*>(object) != gSceneBase + kSceneBarnVtable) {
            // Not the reviewed class: never write into an unknown layout.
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

// Create every frustum of `light` into `owned`. All or nothing: a partial set
// is deleted again.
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
        delete_engine_objects(staged);  // the live table is full
    }
}

// Live edit: rewrite each frustum in place; a changed frustum count (shadow
// toggle on a wide light) re-creates the set. Returns true when recreated.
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

// Create one light or prop. A prop whose model is still loading leaves no live
// entry so the next load revision retries it; a failed model records Failed so
// the reconciler never spins on a bad path.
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
    unsigned char* bytes = static_cast<unsigned char*>(object);
    if (!scene_sandbox::write_matrix3x4(transform, bytes + kObjectPropMatrix))
        return;
    __try {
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
    auto* bytes = static_cast<unsigned char*>(object);
    std::memcpy(bytes + kObjectLightDesc, desc, sizeof(desc));
    write_owner(object, item);
    apply_visibility(object, item);
    __try {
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

// Recreate an existing live light handle so Source 2 reallocates fresh
// shadow-atlas tiles after a move/reshape settles.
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
        // The world died between the tick's validation and this call. Drop the
        // handles without touching a scene system that no longer owns them.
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
            // Bone palettes are world space: a moved character re-solves.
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

// ----- Scene drawer tile drag preview ----------------------------------------------

Item drag_preview_item(const DragPreviewRequest& request) noexcept {
    Item item{};
    // Visible, no shadow and outside the Players matte: a staging ghost.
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

// Write the idle pose at the preview's current root into its palette (bone
// palettes are world space) and grow its culling box to the posed bones.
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

// The idle pose of a character model in model space (held weapons on their
// carriers), or empty when the model is not a posable character. The same
// skeleton read and preset tables create_prop uses; no constraint, cloth or
// clip work is queued for a preview.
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

// Spawn the preview once its model is resident (a first drag of a model
// queues the same async load a placement would).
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
        // meshsystem fell back to a static object: keep it, unposed.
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

// Highest uid among existing placed rows of the preview's model near the drop,
// recorded once when entering hold so dropping a second copy within 48 u does
// not retire immediately on the already-placed copy.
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

// A newly placed row of the preview's model now stands where it was dropped.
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

// Move the live preview to the request's pose (the overlay's drop point).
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

// Game thread, every tick with a live world (before the reconcile, so the
// placed row of a drop and the held preview share at most one frame).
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
    // Drop the request this tick read, unless a new drag replaced it.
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
        // The drop: settle on the final drop point once, then hold still
        // until the placed row spawns there, or time out.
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
} // namespace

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
    ++gIkDragRevision;
}

void set_ik_pelvis_drag_override(std::uint32_t uid, float pelvis_z) noexcept {
    if (!uid || !std::isfinite(pelvis_z))
        return;
    std::lock_guard<std::mutex> lock(gDragMutex);
    gIkDrag.active = true;
    gIkDrag.uid = uid;
    gIkDrag.pelvis = true;
    gIkDrag.pelvis_z = std::clamp(pelvis_z, -rig::kPelvisMax, rig::kPelvisMax);
    ++gIkDragRevision;
}

void clear_ik_drag_override() noexcept {
    std::lock_guard<std::mutex> lock(gDragMutex);
    if (!gIkDrag.active)
        return;
    gIkDrag.active = false;
    ++gIkDragRevision;
}

std::uint64_t live_drag_fingerprint() noexcept {
    // FNV-1a over every active live override, so the camera-preview PiP
    // recaptures exactly when a dragged prop, light, bone or limb moves.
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
        if (gIkDrag.pelvis) {
            mix(&gIkDrag.pelvis_z, sizeof(gIkDrag.pelvis_z));
        } else {
            mix(gIkDrag.target, sizeof(gIkDrag.target));
            mix(&gIkDrag.roll, sizeof(gIkDrag.roll));
        }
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
        // Overlay thread only: the scratch transforms grow once.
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
    // The end-of-timeline check runs on the game thread against its own
    // clock, so it never races advance_anim_clock().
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

// Game thread: the plumes and localized fog volumes last handed to the weather
// pass (count ~0u forces the next publish).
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

// Hands the visible plumes, localized fog volumes, and Stage scatter lights of
// `config` (none when null) to the weather pass, only when they changed.
void publish_plumes(const Config* config) noexcept {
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
    const std::uint32_t light_count =
        (config && fog_count > 0)
            ? scene_sandbox::collect_fog_scatter_lights(*config, next_lights.data(),
                                                        std::uint32_t(next_lights.size()))
            : 0u;
    if (!same_array(next_lights, light_count, gFogScatterLights, gFogScatterLightCount)) {
        gFogScatterLights = next_lights;
        gFogScatterLightCount = light_count;
        weather_runtime::set_fog_scatter_lights(
            light_count ? gFogScatterLights.data() : nullptr, light_count);
    }
}

void clear_plumes() noexcept {
    gPlumeCount = 0;
    gFogVolumeCount = 0;
    gFogScatterLightCount = 0;
    weather_runtime::clear_emitters();
    weather_runtime::clear_fog_volumes();
    weather_runtime::clear_fog_scatter_lights();
}

void tick_on_game_thread() noexcept {
    gTicks.fetch_add(1, std::memory_order_relaxed);
    const bool stopping = gShutdownRequested.load(std::memory_order_acquire) != 0;
    if (!gReady.load(std::memory_order_acquire) && !stopping)
        return;
    if (gLock.test_and_set(std::memory_order_acquire))
        return;
    struct Unlock {
        std::atomic_flag& lock;
        ~Unlock() { lock.clear(std::memory_order_release); }
    } unlock{gLock};
    if (stopping) {
        // Session release: delete every Dolly object while the scene system and
        // world are still valid, then let shutdown() finish the teardown.
        clear_drag_override();
        clear_bone_drag_override();
        clear_ik_drag_override();
        clear_clip_preview();
        reset_anim_transport();
        gFreezeUid.store(0, std::memory_order_release);
        gClothResetUid.store(0, std::memory_order_release);
        clear_drag_preview();
        publish_onion(nullptr);
        gOnionCache = OnionCache{};
        void* dying = gWorld.load(std::memory_order_acquire);
        destroy_drag_preview(!(gDragPreview.world && gDragPreview.world == dying &&
                               world_alive(dying)));
        if (dying && world_alive(dying))
            drop_all(false);
        else
            drop_all(true);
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
        if (killed == gWorld.load(std::memory_order_acquire)) {
            // The override pointed at objects in the destroyed world.
            clear_drag_override();
            clear_bone_drag_override();
            clear_ik_drag_override();
            clear_clip_preview();
            clear_drag_preview();
            reset_anim_transport();
            gFreezeUid.store(0, std::memory_order_release);
            gClothResetUid.store(0, std::memory_order_release);
            destroy_drag_preview(true);
            drop_all(true);
            clear_plumes();
            set_look_config({}, nullptr);
            gWorld.store(nullptr, std::memory_order_release);
            gWorldReady.store(0, std::memory_order_relaxed);
            gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
            gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
        }
    }
    void* world = gWorld.load(std::memory_order_acquire);
    if (world && !world_alive(world)) {
        // The world died without the hook (or before it was installed). Its
        // objects are gone with it; never dereference them again.
        clear_drag_override();
        clear_bone_drag_override();
        clear_ik_drag_override();
        clear_clip_preview();
        clear_drag_preview();
        reset_anim_transport();
        gFreezeUid.store(0, std::memory_order_release);
        gClothResetUid.store(0, std::memory_order_release);
        destroy_drag_preview(true);
        drop_all(true);
        clear_plumes();
        set_look_config({}, nullptr);
        gWorld.store(nullptr, std::memory_order_release);
        gWorldReady.store(0, std::memory_order_relaxed);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
        gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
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
        // World-only Stage FX cues still need the Anim clock even before the
        // sandbox world is observed.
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
        advance_anim_clock(advance_stage_clock());
        return;
    }
    // A live gizmo drag overrides one row's pose for this reconcile only. The
    // private copy is reused so a 120 fps drag allocates nothing per frame.
    DragOverride drag{};
    std::uint64_t drag_revision = 0;
    BoneDragOverride bone_drag{};
    std::uint64_t bone_revision = 0;
    IkDragOverride ik_drag{};
    std::uint64_t ik_revision = 0;
    ClipPreview preview{};
    {
        std::lock_guard<std::mutex> lock(gDragMutex);
        drag = gDrag;
        drag_revision = gDragRevision;
        bone_drag = gBoneDrag;
        bone_revision = gBoneDragRevision;
        ik_drag = gIkDrag;
        ik_revision = gIkDragRevision;
        preview = gClipPreview;
    }
    gBoneDragLive = bone_drag;
    gIkDragLive = ik_drag;
    // A hover preview of a new character or clip starts its own clock.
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
    bool has_cam_lights = false;
    for (std::uint32_t i = 0; i < desired->count; ++i) {
        if (desired->items[i].is_light && desired->items[i].attach_camera()) {
            has_cam_lights = true;
            break;
        }
    }
    const auto cam_rev = gViewCameraRevision.load(std::memory_order_acquire);
    const bool cam_lights_changed =
        has_cam_lights && gViewCameraSet.load(std::memory_order_acquire) &&
        gViewCameraAnglesSet.load(std::memory_order_acquire) &&
        cam_rev != gAppliedCamLightRevision;
    // Nothing changed: leave before the 42 KiB private copy. A stationary frame
    // of a 120 fps drag must stay cheap.
    static Config override_config;
    static bool override_used = false;
    if (desired->sequence == gAppliedSequence && revision == gAppliedLoadRevision &&
        gHandlesGeneration == generation && drag_revision == gAppliedDragRevision &&
        pose_revision == gAppliedPoseRevision && bone_revision == gAppliedBoneDragRevision &&
        ik_revision == gAppliedIkDragRevision && !anim_changed && anim_moves == gAnimMoves &&
        !constraints_changed && constraints_active == gStageConstraintsActive &&
        !cam_lights_changed) {
        // Playing clips still move every frame (the held gizmo pose and the
        // timeline's moves stay on the private copy while they rest).
        const Config& current = override_used ? override_config : *desired;
        set_look_config(desired, &current);
        animate_clips(current);
        sync_appearance(current);
        publish_plumes(&current);
        flush_shadow_refreshes(current, world, drag,
                               stage_step.shot_live || gAnimClockMoving || gAnimScrubbingLive);
        return;
    }
    const bool pose_changed = pose_revision != gAppliedPoseRevision;
    if (pose_changed)
        gAppliedPose = std::atomic_load(&gDesiredPose);
    const Config* effective = desired.get();
    override_used = false;
    if (drag.active || anim_moves || constraints_active || has_cam_lights) {
        override_config = *desired;
        // Keyed moves first; Stage constraints resolve on top of keyed moves;
        // camera-mounted lights resolve against live view; a live gizmo drag wins.
        if (anim_moves && apply_anim_moves(override_config))
            override_used = true;
        if (constraints_active && apply_stage_constraints(override_config))
            override_used = true;
        if (has_cam_lights && gViewCameraSet.load(std::memory_order_acquire) &&
            gViewCameraAnglesSet.load(std::memory_order_acquire)) {
            double cam_pos[3]{}, cam_ang[3]{};
            for (int axis = 0; axis < 3; ++axis) {
                cam_pos[axis] = gViewCamera[axis].load(std::memory_order_relaxed);
                cam_ang[axis] = gViewCameraAngles[axis].load(std::memory_order_relaxed);
            }
            for (std::uint32_t i = 0; i < override_config.count; ++i) {
                if (override_config.items[i].is_light &&
                    override_config.items[i].attach_camera() &&
                    scene_sandbox::resolve_camera_attached_light(override_config.items[i], cam_pos,
                                                                 cam_ang))
                    override_used = true;
            }
            gAppliedCamLightRevision = cam_rev;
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
    if (pose_changed) {
        // A pose edit re-solves every live character; a row the plan just
        // created or moved was already solved with the same pose.
        for (std::size_t index = 0; index < gLiveCount; ++index) {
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
               ik_revision != gAppliedIkDragRevision) {
        // A ring or IK handle drag frame: re-solve only the dragged character
        // (and, on release, the one it last overrode) so a 120 fps drag stays
        // cheap.
        const std::uint32_t current = bone_drag.active ? bone_drag.uid : 0;
        const std::uint32_t current_ik = ik_drag.active ? ik_drag.uid : 0;
        for (std::size_t index = 0; index < gLiveCount; ++index) {
            if (!gLive[index].rig || !gLive[index].object)
                continue;
            const std::uint32_t uid = gLive[index].state.uid;
            if (!uid || (uid != current && uid != gBoneDragSolvedUid && uid != current_ik &&
                         uid != gIkDragSolvedUid))
                continue;
            if (const Item* item = effective->find(uid)) {
                apply_rig_pose(gLive[index], *item);
                sync_drop_shadow(gLive[index], *item, true);
            }
        }
    }
    gBoneDragSolvedUid = bone_drag.active ? bone_drag.uid : 0;
    gAppliedBoneDragRevision = bone_revision;
    gIkDragSolvedUid = ik_drag.active ? ik_drag.uid : 0;
    gAppliedIkDragRevision = ik_revision;
    animate_clips(*effective);
    sync_appearance(*effective);
    publish_plumes(effective);
    flush_shadow_refreshes(*effective, world, drag,
                           stage_step.shot_live || gAnimClockMoving || gAnimScrubbingLive);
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
        destroy_drag_preview(true);
        drop_all(true);
        release_models();
        gWorld.store(nullptr, std::memory_order_release);
        gWorldGeneration.fetch_add(1, std::memory_order_acq_rel);
        gHandlesGeneration = gWorldGeneration.load(std::memory_order_relaxed);
        gPlumeCount = ~0u;
        set_look_config({}, nullptr);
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

} // namespace dolly::scene_sandbox_runtime
