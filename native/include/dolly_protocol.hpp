#pragma once
#include <cstddef>
#include <cstdint>

namespace dolly {
constexpr std::uint32_t kBridgeAbi = 4;
constexpr std::size_t kControlBytes = 2 * 1024 * 1024;
// The editor blocks occupy the first +4096 tail; the attach roster
// (native -> editor) follows at +4096 inside a second 4 KiB page. The Object
// Picker block occupies one appended 4 KiB page after the legacy tail. Replay
// kill events occupy the next optional 32 KiB block, the Scene sandbox
// (DLYSCN01) its own 32 KiB page after that, and the character poses
// (DLYRIG01, 512 rows) a 12 KiB rig page after the sandbox page, and the
// animation timeline (DLYANM01) a 64 KiB Anim page after the rig page, then
// the high-resolution Anim waveform (DLYWAV01) an 8 KiB page after that, then
// the Stage Collab presence page (DLYPER01, dolly_collab_wire.hpp) 4 KiB, then
// the live FX filter page (DLYFXF01, dolly_fx_filter_wire.hpp) 16 KiB, whose
// tail carries the replay loop block (DLYDWS01). Keep
// this in step with dolly/native_bridge.py MAPPING_BYTES and
// dolly/object_wire.SCENE_ANIM_MAPPING_BYTES; the offsets and page sizes are
// the byte-for-byte contract in docs/internal/SCENE_SANDBOX_WIRE.md.
constexpr std::size_t kEditorSceneSandboxOffset = 2 * 1024 * 1024 + 61440;
constexpr std::size_t kEditorSceneSandboxPageBytes = 32768;
constexpr std::size_t kEditorSceneRigOffset = kEditorSceneSandboxOffset + kEditorSceneSandboxPageBytes;
constexpr std::size_t kEditorSceneRigPageBytes = 12288;
constexpr std::size_t kEditorSceneAnimOffset = kEditorSceneRigOffset + kEditorSceneRigPageBytes;
constexpr std::size_t kEditorSceneAnimPageBytes = 65536;
constexpr std::size_t kEditorAnimWaveOffset = kEditorSceneAnimOffset + kEditorSceneAnimPageBytes;
constexpr std::size_t kEditorAnimWavePageBytes = 8192;
constexpr std::size_t kEditorCollabOffset = kEditorAnimWaveOffset + kEditorAnimWavePageBytes;
constexpr std::size_t kEditorCollabPageBytes = 4096;
constexpr std::size_t kEditorFxFilterOffset = kEditorCollabOffset + kEditorCollabPageBytes;
constexpr std::size_t kEditorFxFilterPageBytes = 16384;
// Appended 16 KiB Stage FX multi-CP animation page (DLYFX002, dolly_stage_fx.hpp)
// strictly after the FX filter page so no prior block offset shifts.
constexpr std::size_t kEditorStageFxCpOffset = kEditorFxFilterOffset + kEditorFxFilterPageBytes;
constexpr std::size_t kEditorStageFxCpPageBytes = 16384;
// Appended 16 KiB Stage Constraints page (DLYCON01, dolly_stage_constraints.hpp)
// strictly after DLYFX002 so no prior block offset shifts.
constexpr std::size_t kEditorStageConstraintsOffset =
    kEditorStageFxCpOffset + kEditorStageFxCpPageBytes;
constexpr std::size_t kEditorStageConstraintsPageBytes = 16384;
// Appended 8 KiB Stage + Replay Light Mount / Hero-Only Isolation / Beam Haze
// page (DLYLGT02, dolly_light_mount_wire.hpp) strictly after DLYCON01.
constexpr std::size_t kEditorSceneLightMountOffset =
    kEditorStageConstraintsOffset + kEditorStageConstraintsPageBytes;
constexpr std::size_t kEditorSceneLightMountPageBytes = 8192;
// Appended 4 KiB Kara In-Game Export Queue page (DLYQUE01,
// dolly_render_queue_wire.hpp) strictly after DLYLGT02.
constexpr std::size_t kEditorRenderQueueOffset =
    kEditorSceneLightMountOffset + kEditorSceneLightMountPageBytes;
constexpr std::size_t kEditorRenderQueuePageBytes = 4096;
// Appended 32 KiB Custom Mesh & 3D Text page (DLYMSH01,
// dolly_custom_mesh_dx11.hpp) strictly after DLYQUE01.
constexpr std::size_t kEditorSceneCustomMeshOffset =
    kEditorRenderQueueOffset + kEditorRenderQueuePageBytes;
constexpr std::size_t kEditorSceneCustomMeshPageBytes = 32768;
// Appended 8 KiB Multi-Shot Film Strip page (DLYFLM01, dolly_film_wire.hpp)
// strictly after DLYMSH01.
constexpr std::size_t kEditorFilmStripOffset =
    kEditorSceneCustomMeshOffset + kEditorSceneCustomMeshPageBytes;
constexpr std::size_t kEditorFilmStripPageBytes = 8192;
// Appended 16 KiB Stage FX Extended Cue Overflow page (DLYFX003,
// dolly_stage_fx.hpp, cues 32..95) strictly after DLYFLM01.
constexpr std::size_t kEditorStageFxExtOffset =
    kEditorFilmStripOffset + kEditorFilmStripPageBytes;
constexpr std::size_t kEditorStageFxExtPageBytes = 16384;
// Appended 128 KiB Animation Layers page (DLYLAY01, dolly_anim_layers.hpp)
// strictly after DLYFX003 so no prior block offset shifts.
constexpr std::size_t kEditorAnimLayersOffset =
    kEditorStageFxExtOffset + kEditorStageFxExtPageBytes;
constexpr std::size_t kEditorAnimLayersPageBytes = 131072;
constexpr std::size_t kMappingBytes =
    kEditorAnimLayersOffset + kEditorAnimLayersPageBytes;
static_assert(kEditorSceneSandboxOffset == 2158592, "Scene sandbox wire offset");
static_assert(kEditorSceneRigOffset == 2191360, "Scene rig page offset");
static_assert(kEditorSceneAnimOffset == 2203648, "Anim timeline page offset");
static_assert(kEditorAnimWaveOffset == 2269184, "Anim waveform page offset");
static_assert(kEditorCollabOffset == 2277376, "Collab peer page offset");
static_assert(kEditorFxFilterOffset == 2281472, "FX filter page offset");
static_assert(kEditorStageFxCpOffset == 2297856, "Stage FX multi-CP page offset");
static_assert(kEditorStageConstraintsOffset == 2314240, "Stage Constraints page offset");
static_assert(kEditorSceneLightMountOffset == 2330624, "Light Mount page offset");
static_assert(kEditorRenderQueueOffset == 2338816, "Render Queue page offset");
static_assert(kEditorSceneCustomMeshOffset == 2342912, "Custom mesh page offset");
static_assert(kEditorFilmStripOffset == 2375680, "Film strip page offset");
static_assert(kEditorStageFxExtOffset == 2383872, "Stage FX ext page offset");
static_assert(kEditorAnimLayersOffset == 2400256, "Anim layers page offset");
static_assert(kMappingBytes == 2531328, "Total wire mapping size");
// The replay loop region and bookmarks (DLYDWS01, dolly_demo_workspace_wire.hpp,
// 1,360 bytes) sit in the unused tail of the FX filter page (DLYFXF01 uses
// 13,104 of its 16,384 bytes), so the mapping does not grow.
constexpr std::size_t kEditorDemoWorkspaceOffset = kEditorFxFilterOffset + 13312;
constexpr std::size_t kEditorDemoWorkspaceBytes = 1360;
static_assert(kEditorDemoWorkspaceOffset == 2294784, "Demo workspace block offset");
static_assert(kEditorDemoWorkspaceOffset + kEditorDemoWorkspaceBytes <= kMappingBytes &&
                  kEditorDemoWorkspaceOffset + kEditorDemoWorkspaceBytes <=
                      kEditorFxFilterOffset + kEditorFxFilterPageBytes,
              "DLYDWS01 fits the FX filter page tail");
constexpr std::size_t kPayloadOffset = 1024;
constexpr std::size_t kMaxPayloadBytes = kControlBytes - kPayloadOffset;
constexpr char kControlMagic[8] = {'D', 'L', 'Y', 'C', 'A', 'M', '0', '1'};
constexpr char kStatusMagic[8] = {'D', 'L', 'Y', 'S', 'T', 'A', 'T', '1'};
enum class Mode : std::uint32_t { Release = 0, Hold = 1, Play = 2, HoldCurrent = 3, Manual = 4 };
enum class State : std::uint32_t {
    Starting = 0,
    Probe = 1,
    Armed = 2,
    Playing = 3,
    Completed = 4,
    Stopped = 5,
    Fault = 6,
    Unsupported = 7
};
constexpr std::uint32_t kFrozen = 1;
constexpr std::uint32_t kAspect = 2;
constexpr std::uint32_t kGamePov = 16;
constexpr std::uint32_t kNoSeekRelief = 4;
constexpr std::uint32_t kConfetti = 8;
constexpr std::uint32_t kConfettiDespawnOnGround = 32;
constexpr std::uint32_t kConfettiHeightShift = 16;
constexpr std::uint32_t kConfettiHeightMask = 0xffff;
constexpr std::uint32_t kParticlePresetShift = 6;
constexpr std::uint32_t kParticlePresetMask = 0xf;
constexpr std::uint32_t kParticleIntensityShift = 10;
constexpr std::uint32_t kParticleIntensityMask = 0x3f;
constexpr std::uint32_t kParticleIntensityDefault = 20;
constexpr std::uint32_t kConfettiControlMask =
    kConfetti | kConfettiDespawnOnGround | (kConfettiHeightMask << kConfettiHeightShift) |
    (kParticlePresetMask << kParticlePresetShift) | (kParticleIntensityMask << kParticleIntensityShift);
#pragma pack(push, 1)
struct ControlHeader {
    char magic[8];
    std::uint32_t abi;
    std::uint32_t sequence;
    std::uint32_t command;
    std::uint32_t mode;
    std::uint32_t editor_pid;
    std::uint32_t game_pid;
    std::uint64_t heartbeat;
    std::uint32_t flags;
    std::uint32_t payload_bytes;
    double start_phase;
    double speed;
    char demo_name[512];
};
struct Status {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t state;
    std::uint32_t game_pid;
    std::uint32_t ack_command;
    std::uint32_t error;
    std::uint64_t frame_count;
    double real_time;
    double engine_time;
    double phase;
    std::int32_t tick;
    std::uint32_t paused;
    double original_pose[7];
    double applied_pose[7];
    double original_fov;
    double applied_fov;
    std::uint64_t hook_calls;
    char message[256];
    char demo_name[512];
    double max_frame_interval_ms;
    double frame_interval_ms;
    std::uint32_t effect_count;
    std::uint32_t effect_error;
    std::uint64_t effect_frames;
    double effect_phase;
};
constexpr std::size_t kConfettiDiagnosticsOffset = kControlBytes + 22440;
constexpr std::uint32_t kConfettiDiagnosticsAbi = 1;
constexpr char kConfettiDiagnosticsMagic[8] = {'D', 'L', 'Y', 'C', 'F', 'T', '0', '1'};
struct ConfettiDiagnostics {
    char magic[8];
    std::uint32_t sequence, abi;
    std::uint32_t state, handles;
    std::uint32_t starts, start_failures;
    std::uint32_t frames, running_frames, resets;
    std::uint32_t stop_disabled, stop_reconfigured, stop_seek, stop_backward;
    std::uint32_t stop_invalid, stop_shutdown, stop_create_failed;
    std::uint32_t state_changes;
    double max_backward_delta;
};
#pragma pack(pop)
static_assert(sizeof(ConfettiDiagnostics) == 84, "Python confetti diagnostic layout");
static_assert(kConfettiDiagnosticsOffset + sizeof(ConfettiDiagnostics) <= kMappingBytes,
              "Confetti diagnostics fit the mapping");
static_assert(sizeof(ControlHeader) == 576, "Python control layout must match");
static_assert(offsetof(ControlHeader, heartbeat) == 32, "Heartbeat requires aligned atomic access");
static_assert(offsetof(Status, original_pose) == 72, "Python status layout must match");
static_assert(offsetof(Status, message) == 208, "Python message layout must match");
static_assert(sizeof(Status) == 1016, "Python status size must match");
}
