// Deadlock Dolly native main-view bridge. Exact uploaded module fingerprints
// gate every hook. Runs only in the -dev -insecure process started by Dolly.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "dolly_weather_runtime.hpp"
#include "dolly_lens_rain_runtime.hpp"
#include "dolly_post_fx_runtime.hpp"
#include <windows.h>
#include <shellapi.h>
#include <bcrypt.h>
#include <intrin.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "MinHook.h"
#include "dolly_follow_anchor.hpp"
#include "dolly_light_mount.hpp"
#include "dolly_optical_sampler.hpp"
#include "dolly_capabilities.hpp"
#include "dolly_runtime_generated.hpp"
#include "dolly_optional_hooks.hpp"
#include "dolly_path.hpp"
#include "dolly_effects.hpp"
#include "dolly_protocol.hpp"
#include "dolly_module_residency.hpp"
#include "dolly_minimap_guard.hpp"
#include "dolly_replay_clock.hpp"
#include "dolly_stage.hpp"
#include "dolly_editor.hpp"
#include "dolly_lite.hpp"
#include "dolly_flight.hpp"
#include "dolly_bone_picker.hpp"
#include "dolly_overlay.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_renderer_diagnostics.hpp"
#include "dolly_visualization_runtime.hpp"
#include "dolly_media.hpp"
#include "dolly_video.hpp"
#include "dolly_confetti.hpp"
#include "dolly_stage_fx.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_remote_definitions.hpp"
#include "dolly_seqlock_win.hpp"
// Pulled in again (as a no-op) by dolly_compat_runtime.hpp from inside the
// anonymous namespace below. Declaring it here first keeps `#pragma once` from
// introducing a `dolly` namespace in that anonymous namespace, which would
// shadow the real global `dolly` and make dolly::... ambiguous (MSVC C2872).
#include "dolly_pattern_scan.hpp"
#include "dolly_sound_capture.hpp"
#include "dolly_replay_stream.hpp"
#include "dolly_camera_pip.hpp"
#include "dolly_camera_pip_runtime.hpp"
#include "dolly_replay_lift.hpp"
#include "dolly_live_take.hpp"
#include "dolly_rig_constraints.hpp"
#include "dolly_vnmclip.hpp"
#include "dolly_map_edit_runtime.hpp"
#include "dolly_cvar_unhide_wire.hpp"
#include "dolly_pov_smooth_runtime.hpp"
#include "dolly_proj_follow_runtime.hpp"
#include "dolly_custom_mesh_dx11.hpp"
#include "dolly_panorama_clock.hpp"
#include "dolly_team_colors.hpp"

namespace {
using namespace dolly;
// Reviewed client camera profiles come from native/profiles via
// tools/generate_profile.py (dolly_compat_generated.hpp). Exact SHA-256 matches
// are the fast path. Each profile also carries an AOB signature (fixed bytes +
// wildcard mask) that is a fail-closed fallback: it only matches a build whose
// code is byte-identical modulo relocated addresses, and every derived symbol
// is validated before the hook is installed.
constexpr char kEngineHash[] = "887201acec33837fdb18d73c04f8e0894971d26eebafe992a28a12fada118afb";
constexpr char kUpdatedEngineHash[] =
    "301d042c7443090241d7b83244747bf8a32916f61df60aea5d8a1799f432ef8d";
constexpr char kSeptemberEngineHash[] =
    "5349c2731489931aa37bbb3af9ba1cce7e2d8724bcb6c1a1b5b01db751839ee4";
constexpr char kBuild6726EngineHash[] =
    "6374c9c1381d78b26b880cfeb6da5f73e0e22a502af3ef58982b6d9328d55b26";
constexpr char kBuild6728EngineHash[] =
    "8b846736ddbd833fcc85c943dccc7b7fe3cd13eeef772d1ca375c2961f51a53e";
constexpr char kBuild6739EngineHash[] =
    "0782caed3e1c476389fe2a27a0713d47567a5237f706b151ce7cc34a05dbadc3";
// October 5: the engine2 identity changed; every reviewed vtable and accessor
// kept its RVA (see the 6753 engine audit).
constexpr char kBuild6753EngineHash[] =
    "aac84e48de57844d5499af8fd95c976143efe2f14845ff2409b111eb9ff5ce74";
// October 6: the engine2 identity changed; every reviewed vtable and accessor
// kept its RVA (see the 6757 engine audit).
constexpr char kBuild6757EngineHash[] =
    "084c45473667c65174a9a19c428359ac335c3e990008dbf26c0eef91be44784c";
// October 9: all twelve reviewed replay accessors and primary RTTI tables are unchanged.
constexpr char kBuild6769EngineHash[] =
    "e5e4b2df76ff88d99dd9217e4ccde09bcce9b963327b38963f3ae90ce7e55ac2";
// Build 6779 retains this replay layout; network-service changes are in the generated profile.
constexpr char kBuild6779EngineHash[] =
    "8cba5362c844f9c8bbeab1e54ae8bd8991c2ef54542e5a4536f4e10c7da8d493";
// Build 6782 changes only engine debug metadata; the reviewed code/data are identical.
constexpr char kBuild6782EngineHash[] =
    "34901dc81a2135bb5a7932b47278b2b21550d01513924a3072b244a89bf74110";
// Build 6793 changes only engine debug metadata; the reviewed code and data are identical.
constexpr char kBuild6793EngineHash[] =
    "44bb357a1baf4765043042de3234112e18ea0db7e0b637f18385bb21f8338707";
// Build 6801: independently reviewed named tables and complete accessor bodies.
constexpr char kBuild6801EngineHash[] =
    "f7dd5763050e203361809360b4354ef3f768753bb6e43fb314d4822065d28da6";
constexpr char kBuild6942EngineHash[] = "fd3cca1b1a057f4768180e3a338a7f333c23473260c440c56f797d73310dbc04";
constexpr char kBuild6938EngineHash[] = "065580e4769a54051e00f078954a6add25a8061ba382eb6151392bc79eda240a";
constexpr char kBuild6915EngineHash[] = "3047f41bf4b2a6b4428f2e2404944f754b6825ecce161c5ed05e216029011b61";
constexpr char kBuild6913EngineHash[] = "35d9a994855149d0803cd7b382ab34d3cb4b0a443a799ebf0dcc602bb5d4fd9d";
constexpr char kBuild6912EngineHash[] = "eabdb5ddfd809a772ef5623247780eba87ccbaca52c94ede56903759832f8790";
constexpr char kBuild6905EngineHash[] = "529f1916552d1b8d608a49f48beed6c14dcd7097306e4c1909e9c7cdcf83fc62";
constexpr char kBuild6899EngineHash[] = "b229deb4240fe5cf5ea5a21fc00e462b9a848bf0c7052e078c9a2bf9f4ce6b9b";
constexpr char kBuild6897EngineHash[] = "bba0ad33349fe9fc67034e45e4966e97648f73bed51935f3916d07e81ab586a7";
constexpr char kBuild6866EngineHash[] = "761acbbdeb00fbd16fb4749c9b8e7848db14477432c04bc966d1b43b2d65387f";
constexpr char kBuild6864EngineHash[] = "179c1b91bf6555d22b0b991b5f8d3fbdc4536b6b8d8def0310fb9d26ee5e8cd2";
constexpr char kBuild6861EngineHash[] = "cd066b699ac8cc2d74371f45d2854e562f52c9b66d8ccf1ed1b50cf49f8bd010";
constexpr char kBuild6853EngineHash[] = "e5c84fc8f18a136858af9ec9fc1b2d5ddc745712f63988d58999def32426dcd9";
constexpr char kSound6942Hash[] = "b456ff18c41517798e3f5e5c4f0928a67ec70fff3a89861ed2cd94afd469d0e5";
constexpr char kSound6905Hash[] = "ee98438bc7bd0b4a0e0a8789b4a21c565211240e0dde9e851da6d668303d399a";
constexpr char kSound6899Hash[] = "0344590e897a1904364d2fa09504f71e5981bb048e4dbe6fdcb2bc07ff79b5e3";
constexpr char kSound6897Hash[] = "2746385b85f7d709e0b68462494d1e9d7bd84a3dd1985f8d9ad7801250a5d569";
constexpr char kSound6866Hash[] = "dd412055c28ac69bd4b28e3269ffd2906c5d97389aecd5a947b0069fdc3390ee";
constexpr char kSound6864Hash[] = "f4dd8b65101495c89ba5e97a87b698bd051c80387d392eda1b50c163c7cebe2e";
constexpr char kSound6861Hash[] = "1c8c499b7e1ad14bafddb657a956a7f6223ae0fbe046ba3f087102f4ed280acf";
constexpr char kSound6853Hash[] = "a1a516ce5bb50167a7f259589eea5c6f824de5688e86433a9c170af5f691a488";
constexpr char kSound6726Hash[] =
    "a2f20871181b240b994c3a3b9d5a61fcb52392e991b7ce984c06bf1d55fd642c";
constexpr char kSoundSystemHash[] =
    "5f01b91485f67c980235054c8e1e517b04e34fb53491f26100c8e1c743dd0ba0";
constexpr char kSeptemberSoundSystemHash[] =
    "42123ba07ab346b781c27038eff41f8ae39714b0d3936904d108956c71d8e281";
constexpr char kSound6739Hash[] =
    "15b30cb326d8bbeb7c5fbe7a20aabd3d58d6d790ed344989f8d015c2c290981b";
constexpr char kSound6753Hash[] =
    "1df6e097125504ac6d4863edd4169928697f1f1d440397033b20f2b1e52aa8c2";
    constexpr char kSound6793Hash[] =
        "5b5c6a369e4572066e3c0d8a0e7f88c33d028bab3ceffc1dc4c0ee679e252b50";
constexpr char kSound6801Hash[] =
    "4b21d619383dc1e6220bce245861de4f54c2902987d4096074c6cca36cb8801d";
constexpr std::uintptr_t kDemoGlobal = 0x61b618, kDemoTable = 0x535730, kEngineTable = 0x540128;
struct EngineLayout {
    std::uintptr_t demo_global, demo_table, engine_table;
    std::uintptr_t playing, active, paused, seeking, tick, filename;
};
constexpr EngineLayout kLegacyEngineLayout{kDemoGlobal, kDemoTable, kEngineTable, 0x2ec00, 0x7bf30,
                                           0x368d0,     0x2a240,    0x36910,      0x7bf80};
// September 29: CDemoPlayer fields and CEngineClient slots moved. Call the
// reviewed accessors rather than carrying the old object offsets forward.
constexpr EngineLayout kSeptemberEngineLayout{0x5b9270, 0x4d7f48, 0x4e2848, 0x2d6b0, 0x733e0,
                                              0x34fc0,  0x28c60,  0x35000,  0x73430};
constexpr EngineLayout kEngine6726Layout{0x5b92b0, 0x4d7e88, 0x4e2790, 0x2d590, 0x732c0,
                                         0x34ea0,  0x28b40,  0x34ee0,  0x73310};
// October 1: the reviewed CDemoPlayer/CEngineClient vtables and every
// accessor kept their RVAs; only the engine2 identity changed.
constexpr EngineLayout kEngine6728Layout{0x5b92b0, 0x4d7e88, 0x4e2790, 0x2d590, 0x732c0,
                                         0x34ea0,  0x28b40,  0x34ee0,  0x73310};
constexpr EngineLayout kEngine6853Layout{0x5b9430, 0x4d7e88, 0x4e27f0, 0x2d590, 0x732c0, 0x34ea0, 0x28b40, 0x34ee0, 0x73310};
// Build 6866: CDemoPlayer accessors kept their RVAs; the demo pointer, both vtables and the
// CEngineClient accessors moved. Named slot/body proofs, not carried offsets.
// Build 6905: engine2.dll grew to 0x907000; all reviewed tables, globals and accessors relocated.
constexpr EngineLayout kEngine6905Layout{0x5ba440, 0x4d9ed8, 0x4e4818, 0x2d640, 0x733e0, 0x34ec0, 0x28bf0, 0x34f00, 0x73430};
// Build 6912: same image size; the demo pointer and CDemoPlayer table kept their RVAs, the
// CEngineClient table and every reviewed accessor moved (named slot + masked body proofs vs 6905).
constexpr EngineLayout kEngine6912Layout{0x5ba440, 0x4d9ed8, 0x4e4820, 0x2d460, 0x731a0, 0x34c40, 0x28b30, 0x34c80, 0x731f0};
// Build 6913: same image size; demo pointer and vtables kept their 6912 RVAs, accessors shifted by 0/-0x10.
constexpr EngineLayout kEngine6913Layout{0x5ba440, 0x4d9ed8, 0x4e4820, 0x2d450, 0x73190, 0x34c30, 0x28b30, 0x34c70, 0x731e0};
// Build 6915: same image size; demo pointer, primary vtables, and all 9 replay layout accessors kept their 6913 RVAs (named slot + masked body proofs vs 6913).
constexpr EngineLayout kEngine6915Layout{0x5ba440, 0x4d9ed8, 0x4e4820, 0x2d450, 0x73190, 0x34c30, 0x28b30, 0x34c70, 0x731e0};
// Build 6938: same image size; demo pointer, primary vtables, and all 9 replay layout accessors kept their 6915 RVAs (named slot + masked body proofs vs 6915).
constexpr EngineLayout kEngine6938Layout{0x5ba440, 0x4d9ed8, 0x4e4820, 0x2d450, 0x73190, 0x34c30, 0x28b30, 0x34c70, 0x731e0};
constexpr EngineLayout kEngine6866Layout{0x5b9430, 0x4d8e88, 0x4e37c0, 0x2d560, 0x733b0, 0x34e70, 0x28b10, 0x34eb0, 0x73400};
// Build 6864: every reviewed accessor, both tables and the demo pointer kept their RVAs.
constexpr EngineLayout kEngine6861Layout{0x5b8430, 0x4d7e88, 0x4e27f0, 0x2d560, 0x73290, 0x34e70, 0x28b10, 0x34eb0, 0x732e0};
EngineLayout gEngineLayout = kLegacyEngineLayout;
// The reviewed engine.replay_stream profile of the running engine2.dll, or null.
const dolly::replay_stream::EngineProfile* gReplayStreamProfile = nullptr;
// Movie-audio capture stays reviewed per exact engine identity. A published
// definitions entry cannot widen it.
bool gReviewedMovieAudioEngine = false;
// Identical across every reviewed client build; the exact-hash path re-checks it.
constexpr unsigned char kSetupPrologue[] = {
    0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56,
    0x41, 0x57, 0x48, 0x81, 0xec, 0xc0, 0x08, 0x00, 0x00, 0x0f, 0x29, 0x70, 0xb8, 0x4c, 0x8b, 0xf9};
HMODULE gModule = nullptr;
std::uintptr_t gClient = 0, gEngine = 0;
HANDLE gMapping = nullptr, gEditor = nullptr;
unsigned char* gMemory = nullptr;
std::atomic<bool> gHookInstalled{false};
std::atomic<bool> gDemoSeeking{false};
std::atomic<bool> gReliefAllowed{true};
std::atomic<double> gHeartbeatTime{0};
std::atomic<unsigned> gWorkerError{0};
std::atomic_flag gStatusLock = ATOMIC_FLAG_INIT;
std::atomic<std::uint64_t> gHookCalls{0};
// One main-view callback owns on_view's statics at a time; an overlapping
// main view from another thread is skipped and only counted (not exported).
std::atomic<bool> gMainViewBusy{false};
std::atomic<std::uint64_t> gMainViewOverlaps{0};
LARGE_INTEGER gFrequency{};
using SetupFn = void(__fastcall*)(void*, std::uintptr_t);
SetupFn gOriginalSetup = nullptr;
using Factory = void*(__cdecl*)(const char*, int*);
Factory gOriginalFactory = nullptr;
INIT_ONCE gLoaderOnce = INIT_ONCE_STATIC_INIT;
INIT_ONCE gWorkerOnce = INIT_ONCE_STATIC_INIT;
namespace attach_runtime {
struct Cache;
}
struct Command {
    ControlHeader wire{};
    std::shared_ptr<const NativePath> path;
    std::shared_ptr<const NativeShot> shot;
    std::vector<std::shared_ptr<const attach_runtime::Cache>> attach;
    bool manual = false, has_manual_pose = false;
    CameraPose manual_pose{};
};
std::shared_ptr<const Command> gCommand;

static double now_seconds() noexcept {
    LARGE_INTEGER n{};
    QueryPerformanceCounter(&n);
    return gFrequency.QuadPart ? double(n.QuadPart) / double(gFrequency.QuadPart) : 0;
}
// Keep editor liveness independent of bounded-but-expensive model discovery.
// This thread only observes our mapping/process; it never touches game memory.
class HeartbeatMonitor {
    std::atomic<bool> stopped_{false};
    std::thread thread_;

public:
    HeartbeatMonitor(unsigned char* memory, HANDLE editor)
        : thread_([this, memory, editor] {
              std::uint64_t previous = 0;
              while (!stopped_.load()) {
                  if (WaitForSingleObject(editor, 0) != WAIT_TIMEOUT) {
                      gWorkerError = 30;
                      break;
                  }
                  const auto beat = static_cast<std::uint64_t>(InterlockedCompareExchange64(
                      reinterpret_cast<volatile LONG64*>(memory + 32), 0, 0));
                  if (beat != previous) {
                      previous = beat;
                      gHeartbeatTime = now_seconds();
                  }
                  Sleep(25);
              }
          }) {}
    ~HeartbeatMonitor() {
        stopped_ = true;
        thread_.join();
    }
    HeartbeatMonitor(const HeartbeatMonitor&) = delete;
    HeartbeatMonitor& operator=(const HeartbeatMonitor&) = delete;
};
static std::wstring module_path(HMODULE module) {
    std::vector<wchar_t> p(32768);
    DWORD n = GetModuleFileNameW(module, p.data(), DWORD(p.size()));
    return n && n < p.size() ? std::wstring(p.data(), n) : std::wstring();
}
static std::wstring beside_module(const wchar_t* name) {
    auto path = module_path(gModule);
    auto i = path.find_last_of(L"\\/");
    return i == std::wstring::npos ? std::wstring() : path.substr(0, i + 1) + name;
}
static bool development_flags() {
    int count = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args)
        return false;
    bool dev = false, insecure = false;
    for (int i = 1; i < count; ++i) {
        dev |= _wcsicmp(args[i], L"-dev") == 0;
        insecure |= _wcsicmp(args[i], L"-insecure") == 0;
    }
    LocalFree(args);
    return dev && insecure;
}
static bool read_memory(std::uintptr_t from, void* to, std::size_t bytes) noexcept {
    SIZE_T read = 0;
    return from &&
           ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(from), to, bytes,
                             &read) &&
           read == bytes;
}
template <typename T> static bool read_value(std::uintptr_t address, T& value) noexcept {
    return read_memory(address, &value, sizeof(value));
}
static std::string hash_file(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32]{};
    std::string result;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
        BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) >= 0) {
        std::vector<unsigned char> block(1024 * 1024);
        DWORD n = 0;
        bool okay = true;
        for (;;) {
            if (!ReadFile(file, block.data(), DWORD(block.size()), &n, nullptr)) {
                okay = false;
                break;
            }
            if (!n)
                break;
            if (BCryptHashData(hash, block.data(), n, 0) < 0) {
                okay = false;
                break;
            }
        }
        if (okay && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0) {
            static const char digits[] = "0123456789abcdef";
            for (auto byte : digest) {
                result += digits[byte >> 4];
                result += digits[byte & 15];
            }
        }
    }
    if (hash)
        BCryptDestroyHash(hash);
    if (alg)
        BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(file);
    return result;
}
static void write_status(Status status, bool may_wait = false) noexcept {
    if (!gMemory)
        return;
    while (gStatusLock.test_and_set(std::memory_order_acquire)) {
        if (!may_wait)
            return;
        Sleep(1);
    }
    auto out = gMemory + kControlBytes;
    auto sequence = reinterpret_cast<volatile LONG*>(out + 8);
    LONG old = InterlockedCompareExchange(sequence, 0, 0);
    LONG even = (old & 1) ? old + 1 : old;
    InterlockedExchange(sequence, even + 1);
    std::memcpy(status.magic, kStatusMagic, 8);
    status.abi = kBridgeAbi;
    status.game_pid = GetCurrentProcessId();
    status.real_time = now_seconds();
    std::memcpy(out, &status, 8);
    std::memcpy(out + 12, reinterpret_cast<unsigned char*>(&status) + 12, sizeof(Status) - 12);
    // Optional confetti diagnostics share the status lock and publish with the
    // same seqlock discipline. They never carry engine liveness information.
    const auto confetti_counts = confetti::diagnostics();
    auto* diag = gMemory + kConfettiDiagnosticsOffset;
    auto diag_sequence = reinterpret_cast<volatile LONG*>(diag + 8);
    LONG old_diag = InterlockedCompareExchange(diag_sequence, 0, 0);
    LONG even_diag = (old_diag & 1) ? old_diag + 1 : old_diag;
    InterlockedExchange(diag_sequence, even_diag + 1);
    ConfettiDiagnostics confetti_wire{};
    std::memcpy(confetti_wire.magic, kConfettiDiagnosticsMagic, 8);
    confetti_wire.abi = kConfettiDiagnosticsAbi;
    confetti_wire.state = confetti_counts.state;
    confetti_wire.handles = confetti_counts.handles;
    confetti_wire.starts = confetti_counts.starts;
    confetti_wire.start_failures = confetti_counts.start_failures;
    confetti_wire.frames = confetti_counts.frames;
    confetti_wire.running_frames = confetti_counts.running_frames;
    confetti_wire.resets = confetti_counts.resets;
    confetti_wire.stop_disabled = confetti_counts.stop_disabled;
    confetti_wire.stop_reconfigured = confetti_counts.stop_reconfigured;
    confetti_wire.stop_seek = confetti_counts.stop_seek;
    confetti_wire.stop_backward = confetti_counts.stop_backward;
    confetti_wire.stop_invalid = confetti_counts.stop_invalid;
    confetti_wire.stop_shutdown = confetti_counts.stop_shutdown;
    confetti_wire.stop_create_failed = confetti_counts.stop_create_failed;
    confetti_wire.state_changes = confetti_counts.state_changes;
    confetti_wire.max_backward_delta = confetti_counts.max_backward_delta;
    std::memcpy(diag, &confetti_wire, 8);
    std::memcpy(diag + 12, reinterpret_cast<unsigned char*>(&confetti_wire) + 12,
                sizeof(ConfettiDiagnostics) - 12);
    MemoryBarrier();
    InterlockedExchange(diag_sequence, even_diag + 2);
    MemoryBarrier();
    InterlockedExchange(sequence, even + 2);
    gStatusLock.clear(std::memory_order_release);
}
#include "native_feature_status_win.hpp"

static void startup_status(State state, unsigned error, const char* message) noexcept {
    if (state == State::Unsupported || state == State::Fault)
        gCapabilities.at(Capability::CameraCore) = {CapabilityState::Unavailable,
                                                    CapabilityReason::CoreAdmission};
    publish_native_capabilities();
    Status status{};
    status.state = std::uint32_t(state);
    status.error = error;
    std::snprintf(status.message, sizeof(status.message), "%s", message);
    write_status(status, true);
}
// The last control snapshot the worker refused. An error of zero means none.
struct ControlRejection {
    std::uint32_t sequence = 0;
    std::uint32_t command = 0;
    unsigned error = 0;
};
static bool read_control(ControlHeader& h, std::vector<unsigned char>& payload,
                         std::uint32_t accepted, const ControlRejection& rejected = {}) {
    auto sequence = reinterpret_cast<volatile const LONG*>(gMemory + 12);
    LONG before = *sequence;
    _ReadBarrier();
    if (before == 0 || (before & 1))
        return false;
    std::memcpy(&h, gMemory, sizeof(h));
    // Each publication advances the sequence. A refused snapshot is not copied
    // or parsed again until the editor publishes another one.
    if (rejected.error && std::uint32_t(before) == rejected.sequence &&
        h.command == rejected.command)
        return false;
    if (h.payload_bytes > kMaxPayloadBytes)
        return false;
    // Skip copying up to 2 MiB of already-accepted payload at 200 Hz.
    // The zero-payload flag-change fast path below still runs when payload_bytes == 0.
    if (h.command == accepted && h.payload_bytes != 0)
        return false;
    payload.resize(h.payload_bytes);
    if (h.payload_bytes)
        std::memcpy(payload.data(), gMemory + kPayloadOffset, h.payload_bytes);
    MemoryBarrier();
    LONG after = *sequence;
    if (before != after || (after & 1) || std::memcmp(h.magic, kControlMagic, 8) != 0 ||
        h.abi != kBridgeAbi)
        return false;
    if (h.command == accepted) {
        const auto current = std::atomic_load(&gCommand);
        if (!current || h.payload_bytes)
            return false;
        const auto& previous = current->wire;
        const auto changed = h.flags ^ previous.flags;
        // Confetti and seek-relief settings do not restart the camera's
        // command/clock. Only these flags may change under an already
        // acknowledged command ID.
        return changed && !(changed & ~(kConfettiControlMask | kNoSeekRelief)) &&
               h.mode == previous.mode && h.editor_pid == previous.editor_pid &&
               h.game_pid == previous.game_pid && h.start_phase == previous.start_phase &&
               h.speed == previous.speed &&
               std::memcmp(h.demo_name, previous.demo_name, sizeof(h.demo_name)) == 0;
    }
    return true;
}
static bool read_config(std::wstring& mapping, DWORD& editor_pid) {
    auto p = beside_module(L"dolly_native.cfg");
    HANDLE file = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    char data[1024]{};
    DWORD n = 0;
    bool okay = ReadFile(file, data, sizeof(data) - 1, &n, nullptr) != 0;
    CloseHandle(file);
    if (!okay || !n)
        return false;
    char token[65]{};
    unsigned long pid = 0;
    if (std::sscanf(data, "DOLLY_NATIVE_1\n%64s\n%lu", token, &pid) != 2 ||
        std::strlen(token) != 32 || !pid)
        return false;
    for (const char* s = token; *s; ++s)
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f')))
            return false;
    mapping = L"Local\\DeadlockDollyNative_";
    for (char c : std::string(token))
        mapping += wchar_t(c);
    editor_pid = DWORD(pid);
    return true;
}
static std::uint32_t module_image_size(HMODULE module) {
    if (!module)
        return 0;
    auto base = reinterpret_cast<std::uintptr_t>(module);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!read_value(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        dos.e_lfanew >= 4096 || !read_value(base + dos.e_lfanew, nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        return 0;
    return nt.OptionalHeader.SizeOfImage;
}
static bool module_matches(HMODULE module, const char* expected, std::uint32_t image_size) {
    if (!module || !expected)
        return false;
    const std::uint32_t actual_size = module_image_size(module);
    if (actual_size != image_size)
        return false;
    struct CacheEntry {
        HMODULE module = nullptr;
        std::uint32_t image_size = 0;
        std::string hash;
    };
    static std::mutex cache_mutex;
    static std::vector<CacheEntry> cache;
    std::string cached_hash;
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        for (const auto& entry : cache) {
            if (entry.module == module && entry.image_size == actual_size) {
                cached_hash = entry.hash;
                break;
            }
        }
    }
    if (cached_hash.empty()) {
        cached_hash = hash_file(module_path(module));
        if (!cached_hash.empty()) {
            std::lock_guard<std::mutex> lock(cache_mutex);
            bool present = false;
            for (const auto& entry : cache) {
                if (entry.module == module && entry.image_size == actual_size) {
                    present = true;
                    break;
                }
            }
            if (!present)
                cache.push_back({module, actual_size, cached_hash});
        }
    }
    return cached_hash == expected;
}
// Exact lookup is only for the active generated tables (one per image size). Previously
// reviewed sound builds use the existing unique-signature path, which derives
// their actual RIP-relative voice table and retains its ambiguity checks.
static bool exact_sound_profile(HMODULE module) {
    return module_matches(module, kSoundSystemHash, 0x678000) ||
           module_matches(module, kSound6853Hash, 0x6c1000) ||
           module_matches(module, kSound6942Hash, 0x6c1000);
}
// Definitions published on the repository's default branch and cached by the
// editor. Loaded once in the worker; everything else only reads it. Declared
// before the behaviour headers below because they consult it during setup.
dolly_remote::Definitions gRemoteDefinitions;

static void load_remote_definitions() {
    dolly_remote::Definitions parsed;
    if (!dolly_remote::load(beside_module(L"dolly_definitions.txt").c_str(), parsed))
        return;
    if (parsed.abi != kBridgeAbi)
        return;
    gRemoteDefinitions = parsed;
}
#include "dolly_compat_runtime.hpp"
#include "native_camera_view.hpp"
camera_view::Cache gCameraCache;
#include "native_effects_win.hpp"
#include "native_cvar_unhide_win.hpp"
#include "native_relief_win.hpp"
#include "native_gameplay_effects_win.hpp"

// A speed-curve shot's fixed-step export: the step to the next frame follows
// the curve, so each rendered Play view writes host_framerate through the same
// verified typed ConVar interface the relief cvars use. Bound lazily on the
// first curved fixed-step frame; ExportTimingMixin (Python) still snapshots,
// sets and restores the cvar around the take, so this never restores.
struct HostFramerateStep {
    ReliefCvar cvar{};
    bool tried = false;

    bool ensure_bound() noexcept {
        if (!tried) {
            tried = true;
            cvar.bind("host_framerate", 0.0);
        }
        return cvar.bound && cvar.type == 2;
    }

    bool read(double& out) noexcept {
        return ensure_bound() && cvar.read(out);
    }

    bool write(double rate) noexcept {
        return ensure_bound() && cvar.write(rate);
    }
};
HostFramerateStep gHostFramerateStep;

// Camera-preview PiP (B-16): Source 2 eye adaptation must not see the preview
// camera's luminance during a capture burst, or the main viewport would pulse
// brighter or darker afterwards. While the user's own Auto-Exposure Lock
// (B-02, scene_appearance_flags bit 5) is off, a burst holds
// mat_tonemap_force_rate at 0 and puts back its exact prior value as soon as
// a view renders the main camera again (or anything ends the camera).
// B-02 Auto-Exposure Lock (scene_appearance_flags bit 5).
static bool user_exposure_lock() noexcept {
    return (editor_snapshot().scene_appearance_flags & 32u) != 0;
}
struct PipExposureLock {
    ReliefCvar cvar{};
    bool tried = false, active = false;
    double saved = 0.0;

    void engage() noexcept {
        if (active)
            return;
        if (!tried) {
            tried = true;
            cvar.bind("mat_tonemap_force_rate", 0.0);
        }
        double value = 0.0;
        if (!cvar.bound || !cvar.read(value) || value == 0.0)
            return;
        if (cvar.write(0.0)) {
            saved = value;
            active = true;
        }
    }
    // If the user turned B-02 Auto-Exposure Lock on mid-burst,
    // mat_tonemap_force_rate = 0 is already the value they want: drop the
    // temporary hold without writing the old rate back.
    void restore() noexcept {
        if (!active)
            return;
        active = false;
        if (!user_exposure_lock())
            cvar.write(saved);
    }
};
PipExposureLock gPipExposureLock;

// D1-5: Guarded low-FPS ragdoll preview helper. Enables
// engine_allow_multiple_simulates_per_frame ONLY during live <60 fps replay
// preview and strictly restores 0 during recording, host_framerate > 0, seeks,
// fast-forward (speed > 1.01), or disconnect. Zero-cost no-op if the ConVar
// does not exist or fails safety flags on the active game build.
struct LowFpsRagdollPreviewGuard {
    std::atomic_flag lock = ATOMIC_FLAG_INIT;
    ReliefCvar sim_cvar{};
    ReliefCvar host_fr_cvar{};
    ReliefCvar timescale_cvar{};
    bool tried_sim = false;
    bool tried_host_fr = false;
    bool tried_timescale = false;
    bool active = false;
    double avg_frame_ms = 16.67;

    void update(bool live_replay_preview, bool recording, bool seeking, double command_speed,
                double frame_ms) noexcept {
        if (!gCvar)
            return;
        if (lock.test_and_set(std::memory_order_acquire))
            return;
        struct Unlock {
            std::atomic_flag& f;
            ~Unlock() { f.clear(std::memory_order_release); }
        } unlock{lock};

        if (!tried_sim) {
            tried_sim = true;
            sim_cvar.bind("engine_allow_multiple_simulates_per_frame", 1.0);
        }
        if (!sim_cvar.bound)
            return;

        if (!tried_host_fr) {
            tried_host_fr = true;
            host_fr_cvar.bind("host_framerate", 0.0);
        }
        if (!tried_timescale) {
            tried_timescale = true;
            timescale_cvar.bind("demo_timescale", 1.0);
        }

        if (std::isfinite(frame_ms) && frame_ms >= 0.5 && frame_ms <= 500.0)
            avg_frame_ms += (frame_ms - avg_frame_ms) * 0.15;

        double host_fr = 0.0;
        if (host_fr_cvar.bound)
            host_fr_cvar.read(host_fr);
        double timescale = 1.0;
        if (timescale_cvar.bound)
            timescale_cvar.read(timescale);

        const bool allowed = live_replay_preview && !recording && !seeking &&
                             command_speed <= 1.01 && host_fr <= 1e-6 && timescale <= 1.01;
        // Hysteresis around 60 fps (enable < ~58 fps, disable > ~61 fps) avoids
        // per-frame ConVar writes right on the boundary.
        const bool want_enable =
            allowed && (active ? (avg_frame_ms > (1000.0 / 61.0))
                               : (avg_frame_ms > (1000.0 / 58.0)));

        if (want_enable && !active) {
            if (sim_cvar.write(1.0))
                active = true;
        } else if (!want_enable && active) {
            sim_cvar.write(0.0);
            active = false;
        }
    }

    void restore() noexcept {
        while (lock.test_and_set(std::memory_order_acquire)) {
        }
        if (active && sim_cvar.bound)
            sim_cvar.write(0.0);
        active = false;
        avg_frame_ms = 16.67;
        lock.clear(std::memory_order_release);
    }
};
LowFpsRagdollPreviewGuard gLowFpsRagdollGuard;

// host_framerate for the next frame of a curved fixed-step take: one output
// frame at `fps` advances the phase by map.advance(phase, 1 / fps) - phase.
// Stateless: derived from the phase the frame really has, so float rounding of
// the cvar or a frame of write latency never accumulates into drift.
static double curved_host_framerate(const speed_curve::Map& map, double phase,
                                    std::uint32_t fps) noexcept {
    const double rate = double(fps);
    const double step = map.advance(phase, 1.0 / rate) - phase;
    const double value = step > 0 && std::isfinite(step) ? 1.0 / step : rate;
    return std::clamp(value, rate / speed_curve::kSpeedMax, rate / speed_curve::kSpeedMin);
}
#include "dolly_attach_runtime.hpp"

// Reviewed engine2 identities select one of the compiled replay layouts. A
// published definitions entry may add another accepted engine identity that
// reuses a named layout, but it can never override a compiled one.
static bool resolve_engine_layout(HMODULE engine, EngineLayout& layout) {
    if (module_matches(engine, kBuild6942EngineHash, 0x907000) ||
        module_matches(engine, kBuild6938EngineHash, 0x907000)) {
        layout = kEngine6938Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    if (module_matches(engine, kBuild6915EngineHash, 0x907000)) {
        layout = kEngine6915Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    if (module_matches(engine, kBuild6913EngineHash, 0x907000)) {
        layout = kEngine6913Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    if (module_matches(engine, kBuild6912EngineHash, 0x907000)) {
        layout = kEngine6912Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    if (module_matches(engine, kBuild6905EngineHash, 0x907000)) {
        layout = kEngine6905Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    if (module_matches(engine, kBuild6899EngineHash, 0x906000) ||
        module_matches(engine, kBuild6897EngineHash, 0x906000) ||
        module_matches(engine, kBuild6866EngineHash, 0x906000)) {
        layout = kEngine6866Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    if (module_matches(engine, kBuild6864EngineHash, 0x905000)) {
        layout = kEngine6861Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    if (module_matches(engine, kBuild6861EngineHash, 0x905000)) {
        layout = kEngine6861Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    if (module_matches(engine, kBuild6853EngineHash, 0x906000)) {
        layout = kEngine6853Layout;
        gReviewedMovieAudioEngine = true;
        return true;
    }
    const bool engine6726 = module_matches(engine, kBuild6726EngineHash, 0x906000);
    const bool engine6728 = module_matches(engine, kBuild6728EngineHash, 0x906000);
    const bool engine6739 = module_matches(engine, kBuild6739EngineHash, 0x906000);
    const bool engine6753 = module_matches(engine, kBuild6753EngineHash, 0x906000);
    const bool engine6757 = module_matches(engine, kBuild6757EngineHash, 0x906000);
    const bool engine6779 = module_matches(engine, kBuild6779EngineHash, 0x906000);
    const bool engine6782 = module_matches(engine, kBuild6782EngineHash, 0x906000);
    const bool engine6793 = module_matches(engine, kBuild6793EngineHash, 0x906000);
    const bool engine6801 = module_matches(engine, kBuild6801EngineHash, 0x906000);
    const bool engine6769 = module_matches(engine, kBuild6769EngineHash, 0x906000);
    const bool september_engine = module_matches(engine, kSeptemberEngineHash, 0x906000);
    if (engine6801 || engine6793 || engine6782 || engine6779 || engine6769 || engine6757 ||
        engine6753 || engine6739 || engine6728) {
        layout = kEngine6728Layout;
        gReviewedMovieAudioEngine = engine6801 || engine6793;
        return true;
    }
    if (engine6726) {
        layout = kEngine6726Layout;
        return true;
    }
    if (september_engine) {
        layout = kSeptemberEngineLayout;
        return true;
    }
    if (module_matches(engine, kEngineHash, 0x969000) ||
        module_matches(engine, kUpdatedEngineHash, 0x969000)) {
        layout = kLegacyEngineLayout;
        return true;
    }
    if (!gRemoteDefinitions.loaded)
        return false;
    for (std::size_t i = 0; i < gRemoteDefinitions.engine_count; ++i) {
        const auto& profile = gRemoteDefinitions.engines[i];
        if (!module_matches(engine, profile.sha256, profile.image_size))
            continue;
        const auto* found = dolly_remote::detail::engine_layout(gRemoteDefinitions, profile.layout);
        if (!found)
            return false;
        layout = EngineLayout{found->demo_global, found->demo_table, found->engine_table,
                              found->playing,    found->active,     found->paused,
                              found->seeking,    found->tick,       found->filename};
        return true;
    }
    return false;
}

// Attach preview state resolved by the worker from the published selection.
// The render callback only reads this immutable snapshot: it never walks
// entities, and authored offsets edited by attached fly stay local until the
// result block publishes them back to the editor.
struct AttachPreview {
    std::uint32_t sequence = 0;
    std::uint32_t camera_command = 0;
    attach_runtime::Cache cache;
    attach_runtime::Offsets schema;
    std::array<double, 6> authored{};
    AttachPoint point = AttachPoint::eyes;
    double smoothing = 0.0;
    std::uint32_t handle = 0, entity_index = 0;
    std::uint64_t model = 0;
    std::uint64_t bone_hash = 0;
};

// Offset publications can advance the config sequence while the same camera
// is still moving. Preserve its viewing direction and smoothing across those
// updates, but never across a changed target, mode or selected view.
struct AttachPreviewIdentity {
    std::uint32_t command = 0, selected = 0, handle = 0, entity = 0, point = 0, modes = 0;
    std::uint64_t model = 0, bone = 0;
    std::uintptr_t pawn = 0, identity = 0, node = 0, model_object = 0, bone_array = 0;
    std::array<std::uint32_t, 8> schema{};
    bool operator==(const AttachPreviewIdentity& other) const noexcept {
        return command == other.command && selected == other.selected && handle == other.handle &&
               entity == other.entity && point == other.point && modes == other.modes &&
               model == other.model && bone == other.bone && pawn == other.pawn &&
               identity == other.identity && node == other.node && model_object == other.model_object &&
               bone_array == other.bone_array && schema == other.schema;
    }
};

struct AttachPreviewContinuity {
    bool active = false;
    AttachPreviewIdentity previous{};
    void reset() noexcept { active = false; }
    bool observe(const AttachPreview& preview, const EditorAttachConfig& config,
                 std::uint32_t selected) noexcept {
        AttachPreviewIdentity next{};
        next.command = preview.camera_command;
        next.selected = selected;
        next.handle = preview.handle;
        next.entity = preview.entity_index;
        next.point = static_cast<std::uint32_t>(preview.point);
        next.modes = config.hide & 14;
        next.model = preview.model;
        next.bone = preview.bone_hash;
        next.pawn = preview.cache.pawn;
        next.identity = preview.cache.identity;
        next.node = preview.cache.node;
        next.model_object = preview.cache.model_object;
        next.bone_array = preview.cache.bone_array;
        std::copy(std::begin(config.offsets), std::end(config.offsets), next.schema.begin());
        const bool continued = active && previous == next;
        previous = next;
        active = true;
        return continued;
    }
};
std::shared_ptr<const AttachPreview> gAttachPreview;

// Two slots cover the active source and a blended arrival. A try-lock only
// copies small descriptors/history; game memory reads run outside it. Keeping
// the immutable owner alive prevents cache retirement during a producer read.
struct RenderAttachSource {
    std::shared_ptr<const void> owner;
    const attach_runtime::Cache* cache = nullptr;
    attach_runtime::Offsets schema;
    AttachSegment segment;
    double time = 0;
    std::uint64_t view = 0;
    std::uint32_t scene = 0;
    int tick = 0;
    bool paused = false;
};
struct RenderAttachSlot {
    std::atomic_flag lock = ATOMIC_FLAG_INIT;
    std::atomic<std::uint32_t> handle{0};
    RenderAttachSource source;
    AttachRenderHistory history;
    std::uint64_t recorded = 0;
};
static std::array<RenderAttachSlot, 2> gRenderAttach;
static void observe_attach_pose(std::uint32_t handle, std::uint32_t scene) noexcept {
    for (auto& slot : gRenderAttach) {
        if (slot.handle.load(std::memory_order_relaxed) != handle ||
            slot.lock.test_and_set(std::memory_order_acquire))
            continue;
        auto source = slot.source;
        const bool wanted =
            source.cache && source.scene + 1 == scene && slot.recorded != source.view;
        slot.lock.clear(std::memory_order_release);
        if (!wanted)
            continue;
        AttachSample sample{};
        const char* error = nullptr;
        if (!attach_runtime::sample(source.schema, *source.cache, source.segment, sample, error))
            continue;
        if (slot.lock.test_and_set(std::memory_order_acquire))
            continue;
        if (slot.source.view == source.view && slot.source.cache == source.cache &&
            slot.recorded != source.view) {
            slot.history.record(sample, source.time, source.view);
            slot.recorded = source.view;
        }
        slot.lock.clear(std::memory_order_release);
    }
}
static void rendered_attach_sample(unsigned index, std::shared_ptr<const void> owner,
                                   const attach_runtime::Cache* cache,
                                   const attach_runtime::Offsets& schema,
                                   const AttachSegment& segment, AttachSample& sample, double time,
                                   std::uint64_t view, int tick, bool paused) noexcept {
    if (segment.point == AttachPoint::eyes || !sample.valid)
        return;
    static bool requested = false; // Only the admitted main-view callback calls this.
    if (!requested) {
        player_capture::set_pose_observer(observe_attach_pose);
        requested = true;
    }
    auto& slot = gRenderAttach[index];
    if (slot.lock.test_and_set(std::memory_order_acquire))
        return;
    if (slot.source.cache != cache || slot.source.segment.point != segment.point ||
        slot.source.segment.bone_hash != segment.bone_hash || slot.source.view + 1 != view ||
        slot.source.paused != paused || tick < slot.source.tick ||
        (paused && tick != slot.source.tick)) {
        slot.history.reset();
        slot.recorded = 0;
    }
    slot.history.apply(sample, time, view);
    slot.source = {std::move(owner),
                   cache,
                   schema,
                   segment,
                   time,
                   view,
                   player_capture::pose_scene_frame(),
                   tick,
                   paused};
    slot.handle.store(cache->handle, std::memory_order_relaxed);
    slot.lock.clear(std::memory_order_release);
}

static bool sample_picker(void* context, PickerSample& out, const char*& error) noexcept {
    const auto* preview = static_cast<const AttachPreview*>(context);
    if (!preview || !preview->cache.ready || !preview->cache.picker) {
        error = preview && preview->cache.error ? preview->cache.error
                                                : "The full skeleton is not ready.";
        return false;
    }
    const auto& cache = preview->cache;
    AttachSample check{};
    AttachSegment segment{};
    segment.point = AttachPoint::bone;
    if (!attach_runtime::sample(preview->schema, cache, segment, check, error))
        return false;
    float angles[3]{};
    if (cache.bone_count > kPickerMaxBones ||
        !read_memory(cache.bone_array, out.transforms.data(), std::size_t(cache.bone_count) * 32) ||
        !read_memory(cache.node + preview->schema.angles, angles, sizeof(angles)) ||
        !attach_runtime::sample(preview->schema, cache, segment, check, error)) {
        error = "The player's pose buffer changed. Cancel and reopen Bone Picker.";
        return false;
    }
    // Keep marker positions and attached previews in the same current frame.
    const auto root = out.transforms[cache.root_index];
    for (unsigned index = 0; index < cache.bone_count; ++index)
        for (unsigned axis = 0; axis < 3; ++axis)
            out.transforms[index][axis] =
                float(double(out.transforms[index][axis]) - root[axis] + check.motion_anchor[axis]);
    out.count = cache.bone_count;
    out.aim = check.aim;
    out.facing_yaw = angles[1];
    return std::isfinite(out.facing_yaw);
}

static void publish_picker_result() noexcept {
    if (!gMemory)
        return;
    PickerResult result{};
    picker_result(result);
    auto* destination = gMemory + kPickerResultOffset;
    auto* sequence = reinterpret_cast<volatile LONG*>(destination + 8);
    LONG current = InterlockedCompareExchange(sequence, 0, 0);
    const LONG odd = (current & ~1L) + 1;
    InterlockedExchange(sequence, odd);
    std::memcpy(destination, &result, 8);
    std::memcpy(destination + 12, reinterpret_cast<const unsigned char*>(&result) + 12,
                sizeof(result) - 12);
    MemoryBarrier();
    InterlockedExchange(sequence, odd + 1);
}

static void publish_attach_result(const AttachPreview& preview,
                                  const std::array<double, 6>& offsets,
                                  std::uint32_t failure = 0) noexcept {
    if (!gMemory)
        return;
    EditorAttachResult result{};
    std::memcpy(result.magic, "DLYATR01", 8);
    result.abi = kEditorAttachResultAbi;
    result.flags = failure ? 2 : 1;
    result.reserved2 = failure;
    result.reserved = preview.sequence;
    result.handle = preview.handle;
    result.entity_index = preview.entity_index;
    result.point = std::uint32_t(preview.point);
    result.model = preview.model;
    for (int index = 0; index < 6; ++index)
        result.offset[index] = offsets[index];
    result.smoothing = preview.smoothing;
    attach_runtime::publish_seqlocked(gMemory + kEditorAttachResultOffset, result);
}
CompatResolution gCompat;

// Player scene nodes for weather hero wakes: found by the worker with the roster (every
// 2 s), read by the view thread each frame. A node is re-checked against its pawn before
// each read, so one freed since the last walk is skipped.
std::shared_ptr<const attach_runtime::HeroNodes> gHeroNodes;
std::atomic<bool> gRosterRefreshRequested{false};

struct DemoState {
    bool playing = false, paused = false, engine_paused = false, seeking = false, idle_record = false;
    int tick = 0;
    double time = 0;
    double interval = 0;
    char name[512]{};
};

// Bounded Replay-to-Stage skeletal span readback (L4-08 + L2-02).
// Worker thread owns request polling, hero resolution, buffer preallocation,
// VPK skeleton pose solving and atomic .dlylift JSON writes. The main-view
// callback only acquires a try-lock and performs bounded read_memory calls
// into preallocated slots (zero allocations, zero new engine hooks).
struct ActiveSceneEntity {
    bool active = false;
    attach_runtime::SceneEntity entity{};
    attach_runtime::Cache skel_cache{};
    bool has_skeleton = false;
};

struct ActiveRagdollSlot {
    bool active = false;
    attach_runtime::SceneEntity entity{};
    attach_runtime::Cache skel_cache{};
};

struct ActiveReplayLift {
    static constexpr std::size_t kMaxRagdollSlots = 16;
    replay_lift::ReplayLiftCapture capture;
    attach_runtime::Offsets schema{};
    std::vector<attach_runtime::Cache> caches;
    std::vector<ActiveSceneEntity> scene_caches;
    std::array<ActiveRagdollSlot, kMaxRagdollSlots> ragdoll_slots{};
    std::size_t scene_active_count = 0;
    double next_sample_time = -1.0;
    double started_wall = 0.0;
    double last_sample_wall = 0.0;
    double last_rediscover_wall = 0.0;
    double timeout_wall_s = 22.0;
    std::size_t samples_taken = 0;
    bool complete = false;
};
static std::atomic_flag gReplayLiftLock = ATOMIC_FLAG_INIT;
static std::shared_ptr<ActiveReplayLift> gReplayLift;
static std::uint64_t gLastReplayLiftId = 0;
static std::mutex gReplayLiftFlushMutex;
// Heap-allocated so ExitProcess / DLL_PROCESS_DETACH never invokes ~std::thread() on a joinable thread.
static std::thread* gReplayLiftFlushThread = nullptr;

static bool is_pid_alive(DWORD pid) noexcept {
    if (pid == 0)
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
}

static std::filesystem::path replay_lift_request_path() {
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};
    return std::filesystem::path(buf) / L"DeadlockDolly" / L"cache" / L"replay_lift" /
           L"request.txt";
}

static void sample_replay_lift_view(const DemoState& demo, bool demo_ok, bool stage_mode,
                                    const float cam_xyz[3], const float cam_ang[3],
                                    float cam_fov) noexcept {
    if (stage_mode || !demo_ok || !demo.playing || demo.paused || demo.seeking)
        return;
    if (gReplayLiftLock.test_and_set(std::memory_order_acquire))
        return;
    auto session = gReplayLift;
    if (!session || session->complete) {
        gReplayLiftLock.clear(std::memory_order_release);
        return;
    }
    const auto& req = session->capture.request;
    if (req.start_tick > 0 && demo.tick < req.start_tick) {
        gReplayLiftLock.clear(std::memory_order_release);
        return;
    }
    if (req.end_tick > 0 && demo.tick > req.end_tick) {
        session->complete = true;
        gReplayLiftLock.clear(std::memory_order_release);
        return;
    }
    const double step = 1.0 / double(std::max(1, req.sample_hz));
    if (session->samples_taken > 0 && demo.time < session->next_sample_time - 1e-4) {
        gReplayLiftLock.clear(std::memory_order_release);
        return;
    }
    if (session->samples_taken == 0) {
        session->capture.demo_name = demo.name;
        if (demo.interval > 1e-5 && std::isfinite(demo.interval))
            session->capture.tick_rate = 1.0 / demo.interval;
        session->capture.camera.valid = true;
        for (int i = 0; i < 3; ++i) {
            session->capture.camera.position[i] = cam_xyz[i];
            session->capture.camera.angles[i] = cam_ang[i];
        }
        session->capture.camera.fov = (cam_fov >= 1.0f && cam_fov <= 179.0f) ? double(cam_fov) : 90.0;
    }
    if (session->capture.camera_samples.size() < replay_lift::kMaxSamples) {
        replay_lift::CameraSample cs{};
        cs.tick = demo.tick;
        cs.time_s = demo.time;
        for (int i = 0; i < 3; ++i) {
            cs.position[i] = cam_xyz[i];
            cs.angles[i] = cam_ang[i];
        }
        cs.fov = (cam_fov >= 1.0f && cam_fov <= 179.0f) ? double(cam_fov) : 90.0;
        session->capture.camera_samples.push_back(cs);
    }

    AttachSegment seg{};
    seg.point = AttachPoint::bone;
    const std::size_t hero_count =
        std::min(session->caches.size(), session->capture.heroes.size());
    bool any_ok = false;
    for (std::size_t h = 0; h < hero_count; ++h) {
        const auto& cache = session->caches[h];
        auto& track = session->capture.heroes[h];
        if (!cache.ready || !cache.bone_ready || track.frame_count >= track.frames.size())
            continue;
        AttachSample check{};
        const char* err = nullptr;
        bool pawn_ok = attach_runtime::sample(session->schema, cache, seg, check, err);
        auto& frame = track.frames[track.frame_count];
        bool sampled = false;
        if (pawn_ok) {
            const std::uint32_t copy_count = static_cast<std::uint32_t>(
                std::min<std::size_t>(cache.bone_count, frame.transforms.size()));
            float origin[3]{};
            float angles[3]{};
            if (copy_count > 0 &&
                read_memory(cache.bone_array, frame.transforms.data(),
                            std::size_t(copy_count) * sizeof(replay_lift::RawBoneTransform)) &&
                read_memory(cache.node + session->schema.origin, origin, sizeof(origin)) &&
                read_memory(cache.node + session->schema.angles, angles, sizeof(angles)) &&
                attach_runtime::sample(session->schema, cache, seg, check, err)) {
                frame.tick = demo.tick;
                frame.time_s = demo.time;
                frame.is_ragdoll = false;
                frame.bone_count = copy_count;
                for (int i = 0; i < 3; ++i) {
                    frame.origin[i] = origin[i];
                    frame.angles[i] = angles[i];
                    frame.eye_angles[i] = float(check.aim[i]);
                }
                sampled = true;
            }
        }
        // Hero death->ragdoll handoff: if pawn sampling failed, look for a matched
        // nearby active ragdoll with the same model_token and sample its live bones
        // + full 3-axis (pitch, yaw, roll) root transform with is_ragdoll = true.
        if (!sampled && req.include_ragdolls && track.model_token != 0) {
            const bool have_prev = track.frame_count > 0;
            const float prev_org[3] = {
                have_prev ? track.frames[track.frame_count - 1].origin[0] : 0.0f,
                have_prev ? track.frames[track.frame_count - 1].origin[1] : 0.0f,
                have_prev ? track.frames[track.frame_count - 1].origin[2] : 0.0f,
            };
            const ActiveRagdollSlot* best_rag = nullptr;
            float best_d2 = 1e30f;
            float best_org[3]{};
            float best_ang[3]{};
            for (const auto& rag : session->ragdoll_slots) {
                if (!rag.active || rag.entity.model != track.model_token ||
                    !rag.skel_cache.bone_ready)
                    continue;
                if (!attach_runtime::sample_scene_entity_valid(session->schema, rag.entity))
                    continue;
                float rorg[3]{};
                float rang[3]{};
                if (!read_memory(rag.entity.node + session->schema.origin, rorg, sizeof(rorg)) ||
                    !read_memory(rag.entity.node + session->schema.angles, rang, sizeof(rang)))
                    continue;
                if (!std::isfinite(rorg[0]) || !std::isfinite(rorg[1]) || !std::isfinite(rorg[2]) ||
                    !std::isfinite(rang[0]) || !std::isfinite(rang[1]) || !std::isfinite(rang[2]))
                    continue;
                float d2 = 0.0f;
                if (have_prev) {
                    const float dx = rorg[0] - prev_org[0];
                    const float dy = rorg[1] - prev_org[1];
                    const float dz = rorg[2] - prev_org[2];
                    d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 > 1200.0f * 1200.0f)
                        continue;
                }
                if (d2 < best_d2) {
                    best_d2 = d2;
                    best_rag = &rag;
                    for (int i = 0; i < 3; ++i) {
                        best_org[i] = rorg[i];
                        best_ang[i] = rang[i];
                    }
                }
            }
            if (best_rag) {
                const std::uint32_t copy_count = static_cast<std::uint32_t>(
                    std::min<std::size_t>(best_rag->skel_cache.bone_count,
                                          frame.transforms.size()));
                if (copy_count > 0 &&
                    attach_runtime::sample_scene_skeleton_valid(best_rag->skel_cache) &&
                    read_memory(best_rag->skel_cache.bone_array, frame.transforms.data(),
                                std::size_t(copy_count) * sizeof(replay_lift::RawBoneTransform)) &&
                    attach_runtime::sample_scene_entity_valid(session->schema, best_rag->entity) &&
                    attach_runtime::sample_scene_skeleton_valid(best_rag->skel_cache)) {
                    frame.tick = demo.tick;
                    frame.time_s = demo.time;
                    frame.is_ragdoll = true;
                    frame.bone_count = copy_count;
                    for (int i = 0; i < 3; ++i) {
                        frame.origin[i] = best_org[i];
                        frame.angles[i] = best_ang[i];
                        frame.eye_angles[i] = best_ang[i];
                    }
                    sampled = true;
                }
            }
        }
        if (sampled) {
            ++track.frame_count;
            any_ok = true;
        }
    }

    // Sample nearby world NPCs / objectives / ragdolls / props into preallocated
    // slots with zero allocations.
    const std::size_t scene_count =
        std::min(session->scene_active_count,
                 std::min(session->scene_caches.size(), session->capture.scene_entities.size()));
    for (std::size_t si = 0; si < scene_count; ++si) {
        const auto& sc = session->scene_caches[si];
        auto& track = session->capture.scene_entities[si];
        if (!sc.active || track.frame_count >= track.frames.size())
            continue;
        if (!attach_runtime::sample_scene_entity_valid(session->schema, sc.entity))
            continue;
        float origin[3]{};
        float angles[3]{};
        if (!read_memory(sc.entity.node + session->schema.origin, origin, sizeof(origin)) ||
            !read_memory(sc.entity.node + session->schema.angles, angles, sizeof(angles)))
            continue;
        if (!std::isfinite(origin[0]) || !std::isfinite(origin[1]) || !std::isfinite(origin[2]) ||
            !std::isfinite(angles[0]) || !std::isfinite(angles[1]) || !std::isfinite(angles[2]))
            continue;
        auto& frame = track.frames[track.frame_count];
        frame.bone_count = 0;
        if (sc.has_skeleton && sc.skel_cache.bone_ready && !frame.transforms.empty()) {
            const std::uint32_t copy_count = static_cast<std::uint32_t>(
                std::min<std::size_t>(sc.skel_cache.bone_count, frame.transforms.size()));
            if (copy_count > 0 &&
                attach_runtime::sample_scene_skeleton_valid(sc.skel_cache) &&
                read_memory(sc.skel_cache.bone_array, frame.transforms.data(),
                            std::size_t(copy_count) * sizeof(replay_lift::RawBoneTransform)) &&
                attach_runtime::sample_scene_entity_valid(session->schema, sc.entity) &&
                attach_runtime::sample_scene_skeleton_valid(sc.skel_cache)) {
                frame.bone_count = copy_count;
            }
        }
        frame.tick = demo.tick;
        frame.time_s = demo.time;
        for (int i = 0; i < 3; ++i) {
            frame.origin[i] = origin[i];
            frame.angles[i] = angles[i];
        }
        if (track.spawn_time_s < 0.0)
            track.spawn_time_s = demo.time;
        track.despawn_time_s = demo.time;
        ++track.frame_count;
    }

    if (any_ok) {
        ++session->samples_taken;
        session->next_sample_time = demo.time + step;
        session->last_sample_wall = now_seconds();
        if (static_cast<int>(session->samples_taken) >= req.max_samples ||
            (req.end_tick > 0 && demo.tick >= req.end_tick)) {
            session->complete = true;
        }
    }
    gReplayLiftLock.clear(std::memory_order_release);
}

static void flush_replay_lift_capture(std::shared_ptr<ActiveReplayLift> session) noexcept {
    if (!session)
        return;
    try {
        // Drop unused preallocated placeholder slots before pose solving & serialization.
        if (session->scene_active_count < session->capture.scene_entities.size()) {
            session->capture.scene_entities.resize(session->scene_active_count);
        }

        // Solve Stage-parity bone overrides against each hero's VPK bind skeleton.
        const auto exe = std::filesystem::path(module_path(nullptr));
        const auto vpk_path =
            exe.parent_path().parent_path().parent_path() / "citadel" / "pak01_dir.vpk";
        std::shared_ptr<vnmclip::ClipLibrary> lib;
        if (std::filesystem::exists(vpk_path)) {
            std::string err;
            lib = vnmclip::ClipLibrary::open(vpk_path, &err);
        }
        if (lib) {
            for (auto& hero : session->capture.heroes) {
                if (hero.frame_count == 0 || hero.model_path.empty())
                    continue;
                std::string canonical = hero.model_path;
                std::transform(canonical.begin(), canonical.end(), canonical.begin(),
                               [](unsigned char c) { return char(std::tolower(c)); });
                if (canonical.size() > 5 &&
                    canonical.compare(canonical.size() - 5, 5, ".vmdl") == 0)
                    canonical += "_c";
                std::vector<std::uint8_t> bytes;
                rig::ModelResource model;
                if (lib->read(canonical, bytes) &&
                    rig::load_model_resource(bytes.data(), bytes.size(), model)) {
                    replay_lift::solve_track_poses(model.skeleton, hero, 64, 1.0f);
                }
            }
            for (auto& ent : session->capture.scene_entities) {
                if (!ent.has_skeleton || ent.frame_count == 0 || ent.model_path.empty())
                    continue;
                std::string canonical = ent.model_path;
                std::transform(canonical.begin(), canonical.end(), canonical.begin(),
                               [](unsigned char c) { return char(std::tolower(c)); });
                if (canonical.size() > 5 &&
                    canonical.compare(canonical.size() - 5, 5, ".vmdl") == 0)
                    canonical += "_c";
                std::vector<std::uint8_t> bytes;
                rig::ModelResource model;
                if (lib->read(canonical, bytes) &&
                    rig::load_model_resource(bytes.data(), bytes.size(), model)) {
                    replay_lift::solve_scene_entity_poses(model.skeleton, ent, 64, 1.0f);
                }
            }
        }

        const std::string json = replay_lift::serialize_lift_json(session->capture);
        const std::filesystem::path out_path =
            std::filesystem::u8path(session->capture.request.output_path);
        if (!out_path.parent_path().empty())
            std::filesystem::create_directories(out_path.parent_path());
        const auto tmp_path = out_path.wstring() + L".tmp";
        {
            std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
            ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
            ofs.flush();
        }
        MoveFileExW(tmp_path.c_str(), out_path.wstring().c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    } catch (...) {
    }
}

static void join_replay_lift_flush() noexcept {
    std::thread* prev = nullptr;
    {
        std::lock_guard<std::mutex> lock(gReplayLiftFlushMutex);
        prev = gReplayLiftFlushThread;
        gReplayLiftFlushThread = nullptr;
    }
    if (prev) {
        if (prev->joinable()) {
            if (prev->get_id() == std::this_thread::get_id())
                prev->detach();
            else
                prev->join();
        }
        delete prev;
    }
}

static void launch_replay_lift_flush(std::shared_ptr<ActiveReplayLift> session) noexcept {
    if (!session)
        return;
    join_replay_lift_flush();
    std::thread* flush_thread = nullptr;
    try {
        flush_thread = new std::thread(
            [s = session]() noexcept { flush_replay_lift_capture(std::move(s)); });
        std::thread* prev = nullptr;
        {
            std::lock_guard<std::mutex> lock(gReplayLiftFlushMutex);
            prev = gReplayLiftFlushThread;
            gReplayLiftFlushThread = flush_thread;
        }
        if (prev) {
            if (prev->joinable()) {
                if (prev->get_id() == std::this_thread::get_id())
                    prev->detach();
                else
                    prev->join();
            }
            delete prev;
        }
        return;
    } catch (...) {
        delete flush_thread;
    }
    flush_replay_lift_capture(std::move(session));
}

static void cancel_replay_lift_session() noexcept {
    std::shared_ptr<ActiveReplayLift> cancelled;
    while (gReplayLiftLock.test_and_set(std::memory_order_acquire))
        Sleep(1);
    if (gReplayLift) {
        gReplayLift->complete = true;
        cancelled = std::move(gReplayLift);
    }
    gReplayLiftLock.clear(std::memory_order_release);
    cancelled.reset();
    join_replay_lift_flush();
}

static void poll_replay_lift_worker(HMODULE client, double now) noexcept {
    // 1. Check if an active session finished, timed out, or needs periodic mid-span
    // re-discovery (~250ms) of newly spawned NPCs / ragdolls into preallocated slots.
    std::shared_ptr<ActiveReplayLift> finished;
    std::shared_ptr<ActiveReplayLift> active_for_rediscover;
    attach_runtime::Offsets rediscover_schema{};
    replay_lift::ReplayLiftRequest rediscover_req{};
    std::vector<std::uint32_t> tracked_scene_handles;
    std::vector<std::uint32_t> tracked_ragdoll_handles;
    std::vector<std::array<float, 3>> rediscover_refs;
    std::size_t scene_room = 0;

    while (gReplayLiftLock.test_and_set(std::memory_order_acquire))
        Sleep(1);
    if (gReplayLift) {
        const bool idle_done =
            gReplayLift->samples_taken > 0 && (now - gReplayLift->last_sample_wall) > 3.5;
        const bool no_sample_timeout =
            gReplayLift->samples_taken == 0 && (now - gReplayLift->started_wall) > 10.0;
        const bool hard_timeout = (now - gReplayLift->started_wall) > gReplayLift->timeout_wall_s;
        if (gReplayLift->complete || idle_done || no_sample_timeout || hard_timeout) {
            if ((no_sample_timeout || hard_timeout) && gReplayLift->samples_taken == 0 &&
                gReplayLift->capture.error.empty())
                gReplayLift->capture.error = "Timed out waiting for replay ticks in span.";
            gReplayLift->complete = true;
            finished = std::move(gReplayLift);
        } else if (client && (now - gReplayLift->last_rediscover_wall) >= 0.25) {
            gReplayLift->last_rediscover_wall = now;
            active_for_rediscover = gReplayLift;
            rediscover_schema = gReplayLift->schema;
            rediscover_req = gReplayLift->capture.request;
            scene_room = (gReplayLift->scene_active_count < gReplayLift->scene_caches.size())
                             ? (gReplayLift->scene_caches.size() - gReplayLift->scene_active_count)
                             : 0;
            for (std::size_t si = 0; si < gReplayLift->scene_active_count; ++si) {
                if (gReplayLift->scene_caches[si].active)
                    tracked_scene_handles.push_back(gReplayLift->scene_caches[si].entity.handle);
            }
            for (auto& rag : gReplayLift->ragdoll_slots) {
                if (rag.active) {
                    if (!attach_runtime::sample_scene_entity_valid(gReplayLift->schema, rag.entity)) {
                        rag.active = false;
                    } else {
                        tracked_ragdoll_handles.push_back(rag.entity.handle);
                    }
                }
            }
            for (const auto& h : gReplayLift->capture.heroes) {
                if (h.frame_count > 0) {
                    const auto& f = h.frames[h.frame_count - 1];
                    rediscover_refs.push_back({f.origin[0], f.origin[1], f.origin[2]});
                }
            }
        }
    }
    gReplayLiftLock.clear(std::memory_order_release);
    if (finished) {
        launch_replay_lift_flush(std::move(finished));
        return;
    }
    if (active_for_rediscover) {
        try {
            std::uintptr_t entity_system = 0;
            if (attach_runtime::locate_entity_system(client, entity_system)) {
                auto has_handle = [](const std::vector<std::uint32_t>& vec, std::uint32_t h) {
                    return std::find(vec.begin(), vec.end(), h) != vec.end();
                };
                // 1a. Refresh ragdoll pool for hero death->ragdoll handoff.
                std::vector<ActiveRagdollSlot> new_ragdolls;
                if (rediscover_req.include_ragdolls) {
                    std::vector<attach_runtime::SceneEntity> rags;
                    if (attach_runtime::walk_ragdoll_entities(entity_system, rediscover_schema,
                                                              rags)) {
                        for (const auto& r : rags) {
                            if (has_handle(tracked_ragdoll_handles, r.handle))
                                continue;
                            ActiveRagdollSlot slot{};
                            if (attach_runtime::resolve_scene_entity_skeleton(
                                    rediscover_schema, r, slot.skel_cache)) {
                                slot.active = true;
                                slot.entity = r;
                                new_ragdolls.push_back(std::move(slot));
                            }
                        }
                    }
                }
                // 1b. Discover newly spawned NPCs / ragdolls into remaining preallocated slots.
                struct PreparedScene {
                    ActiveSceneEntity cache;
                    replay_lift::SceneEntityTrack track;
                };
                std::vector<PreparedScene> new_scenes;
                if (rediscover_req.include_scene_entities && scene_room > 0) {
                    std::vector<attach_runtime::SceneEntity> raw_ents;
                    if (attach_runtime::walk_scene_entities(entity_system, rediscover_schema,
                                                            raw_ents)) {
                        struct Ranked {
                            attach_runtime::SceneEntity ent;
                            std::string kind;
                            int priority = 3;
                            float d2 = 0.0f;
                        };
                        std::vector<Ranked> ranked;
                        for (const auto& ent : raw_ents) {
                            if (has_handle(tracked_scene_handles, ent.handle))
                                continue;
                            std::string kind;
                            int prio = 3;
                            if (!replay_lift::classify_scene_entity(ent.designer_name,
                                                                    ent.model_path, kind, prio))
                                continue;
                            if (kind == "ragdoll" && !rediscover_req.include_ragdolls)
                                continue;
                            float best_d2 = 0.0f;
                            if (!rediscover_refs.empty()) {
                                best_d2 = 1e30f;
                                for (const auto& ref : rediscover_refs) {
                                    const float dx = ent.origin[0] - ref[0];
                                    const float dy = ent.origin[1] - ref[1];
                                    const float dz = ent.origin[2] - ref[2];
                                    const float d2 = dx * dx + dy * dy + dz * dz;
                                    if (d2 < best_d2)
                                        best_d2 = d2;
                                }
                                const float max_r =
                                    (prio == 1) ? std::max(rediscover_req.scene_radius, 4800.0f)
                                    : (prio == 2) ? rediscover_req.scene_radius
                                                  : std::min(rediscover_req.scene_radius, 1800.0f);
                                if (best_d2 > max_r * max_r)
                                    continue;
                            }
                            ranked.push_back({ent, std::move(kind), prio, best_d2});
                        }
                        std::sort(ranked.begin(), ranked.end(),
                                  [](const Ranked& a, const Ranked& b) {
                                      if (a.priority != b.priority)
                                          return a.priority < b.priority;
                                      return a.d2 < b.d2;
                                  });
                        const std::size_t take = std::min(ranked.size(), scene_room);
                        for (std::size_t i = 0; i < take; ++i) {
                            const auto& item = ranked[i];
                            PreparedScene prep;
                            prep.cache.active = true;
                            prep.cache.entity = item.ent;
                            prep.track.handle = item.ent.handle;
                            prep.track.entity_index = item.ent.entity_index;
                            prep.track.model_token = item.ent.model;
                            prep.track.kind = item.kind;
                            prep.track.designer_name = item.ent.designer_name;
                            prep.track.model_path = item.ent.model_path;
                            prep.track.priority = item.priority;
                            if (item.priority <= 2 &&
                                attach_runtime::resolve_scene_entity_skeleton(
                                    rediscover_schema, item.ent, prep.cache.skel_cache)) {
                                prep.cache.has_skeleton = true;
                                prep.track.has_skeleton = true;
                                prep.track.root_index = prep.cache.skel_cache.root_index;
                                prep.track.bone_names.reserve(
                                    prep.cache.skel_cache.picker->bones.size());
                                prep.track.bone_source_indices.reserve(
                                    prep.cache.skel_cache.picker->bones.size());
                                for (const auto& b : prep.cache.skel_cache.picker->bones) {
                                    prep.track.bone_names.emplace_back(b.name);
                                    prep.track.bone_source_indices.push_back(b.source_index);
                                }
                            }
                            const std::size_t bone_cap =
                                prep.cache.has_skeleton
                                    ? std::min<std::size_t>(prep.cache.skel_cache.bone_count,
                                                            replay_lift::kMaxBones)
                                    : 0u;
                            prep.track.frames.resize(
                                static_cast<std::size_t>(rediscover_req.max_samples));
                            if (bone_cap > 0) {
                                for (auto& f : prep.track.frames)
                                    f.transforms.resize(bone_cap);
                            }
                            new_scenes.push_back(std::move(prep));
                        }
                    }
                }
                if (!new_ragdolls.empty() || !new_scenes.empty()) {
                    while (gReplayLiftLock.test_and_set(std::memory_order_acquire))
                        Sleep(1);
                    if (gReplayLift == active_for_rediscover && !gReplayLift->complete) {
                        for (auto& rag : new_ragdolls) {
                            for (auto& dst : gReplayLift->ragdoll_slots) {
                                if (!dst.active ||
                                    !attach_runtime::sample_scene_entity_valid(
                                        gReplayLift->schema, dst.entity)) {
                                    dst = std::move(rag);
                                    break;
                                }
                            }
                        }
                        for (auto& prep : new_scenes) {
                            if (gReplayLift->scene_active_count >=
                                    gReplayLift->scene_caches.size() ||
                                gReplayLift->scene_active_count >=
                                    gReplayLift->capture.scene_entities.size())
                                break;
                            const std::size_t slot = gReplayLift->scene_active_count++;
                            gReplayLift->scene_caches[slot] = std::move(prep.cache);
                            gReplayLift->capture.scene_entities[slot] = std::move(prep.track);
                        }
                    }
                    gReplayLiftLock.clear(std::memory_order_release);
                }
            }
        } catch (...) {
        }
        return;
    }

    // 2. Poll request.txt at ~10 Hz when idle.
    static double last_poll = 0.0;
    if (now - last_poll < 0.1)
        return;
    last_poll = now;

    try {
        const auto req_path = replay_lift_request_path();
        if (req_path.empty() || !std::filesystem::exists(req_path))
            return;
        std::ifstream ifs(req_path, std::ios::binary);
        if (!ifs)
            return;
        std::string text((std::istreambuf_iterator<char>(ifs)),
                         std::istreambuf_iterator<char>());
        replay_lift::ReplayLiftRequest req;
        const bool parsed = replay_lift::parse_request_text(text, req);
        req.target_pid = replay_lift::parse_target_pid(text);
        ifs.close();
        const std::uint32_t cur_pid = static_cast<std::uint32_t>(GetCurrentProcessId());
        if (req.target_pid != 0 && req.target_pid != cur_pid) {
            if (!is_pid_alive(static_cast<DWORD>(req.target_pid))) {
                std::error_code rm_ec;
                std::filesystem::remove(req_path, rm_ec);
            }
            return;
        }
        if (!parsed || req.id <= gLastReplayLiftId)
            return;
        gLastReplayLiftId = req.id;
        // Consume the request file immediately so a stale request never re-triggers
        // on a later Stage launch or replay restart.
        {
            std::error_code rm_ec;
            std::filesystem::remove(req_path, rm_ec);
        }

        auto session = std::make_shared<ActiveReplayLift>();
        session->capture.request = req;
        session->started_wall = now;
        session->last_sample_wall = now;
        session->last_rediscover_wall = now;
        const double span_s = (req.end_tick > req.start_tick)
                                  ? double(req.end_tick - req.start_tick) / 64.0
                                  : 3.0;
        session->timeout_wall_s = std::max(22.0, span_s * 3.0 + 12.0);

        EditorAttachConfig attach_cfg{};
        if (!client) {
            session->capture.error = "Client module unavailable for replay lift.";
            session->complete = true;
            launch_replay_lift_flush(std::move(session));
            return;
        }
        if (editor_attach_config(attach_cfg)) {
            session->schema = attach_runtime::offsets_from(attach_cfg);
        } else if (req.has_offsets) {
            session->schema.scene_node = req.offsets[0];
            session->schema.owner = req.offsets[1];
            session->schema.origin = req.offsets[2];
            session->schema.angles = req.offsets[3];
            session->schema.view_offset = req.offsets[4];
            session->schema.eye_angles = req.offsets[5];
            session->schema.child = req.offsets[6];
            session->schema.sibling = req.offsets[7];
        } else {
            session->capture.error = "Attach runtime offsets unavailable for replay lift.";
            session->complete = true;
            launch_replay_lift_flush(std::move(session));
            return;
        }
        std::uintptr_t entity_system = 0;
        std::vector<attach_runtime::PlayerEntity> players;
        if (!attach_runtime::locate_entity_system(client, entity_system) ||
            !attach_runtime::walk_players(entity_system, players)) {
            session->capture.error = "No live replay players found for skeletal lift.";
            session->complete = true;
            launch_replay_lift_flush(std::move(session));
            return;
        }

        AttachSegment resolve_seg{};
        resolve_seg.point = AttachPoint::eyes;
        for (const auto& player : players) {
            if (static_cast<int>(session->caches.size()) >= req.max_heroes)
                break;
            if (req.filter == replay_lift::HeroFilter::Selected && req.selected_handle != 0 &&
                player.handle != req.selected_handle)
                continue;
            AttachTarget target{};
            target.handle = player.handle;
            target.entity_id = player.handle & 0x7fffu;
            attach_runtime::Cache cache;
            const char* err = nullptr;
            if (!attach_runtime::resolve(client, session->schema, target, resolve_seg, cache, err,
                                         true) ||
                !cache.ready || !cache.bone_ready || !cache.picker) {
                continue;
            }
            cache.bone_index = cache.root_index;
            replay_lift::HeroTrack track;
            track.handle = cache.handle;
            track.entity_index = cache.entity_index;
            track.model_token = cache.model;
            track.root_index = cache.root_index;
            char model_buf[256]{};
            if (attach_runtime::read_c_string(cache.name_pointer, model_buf, sizeof(model_buf)))
                track.model_path = model_buf;
            track.bone_names.reserve(cache.picker->bones.size());
            track.bone_source_indices.reserve(cache.picker->bones.size());
            for (const auto& b : cache.picker->bones) {
                track.bone_names.emplace_back(b.name);
                track.bone_source_indices.push_back(b.source_index);
            }
            const std::size_t bone_cap =
                std::min<std::size_t>(cache.bone_count, replay_lift::kMaxBones);
            track.frames.resize(static_cast<std::size_t>(req.max_samples));
            for (auto& f : track.frames)
                f.transforms.resize(bone_cap);
            session->caches.push_back(std::move(cache));
            session->capture.heroes.push_back(std::move(track));
        }

        if (session->caches.empty()) {
            session->capture.error = "No hero skeletons could be resolved for replay lift.";
            session->complete = true;
            launch_replay_lift_flush(std::move(session));
            return;
        }

        // Pre-seed live ragdoll pool if ragdolls are already present at span start.
        if (req.include_ragdolls) {
            std::vector<attach_runtime::SceneEntity> init_rags;
            if (attach_runtime::walk_ragdoll_entities(entity_system, session->schema, init_rags)) {
                std::size_t ridx = 0;
                for (const auto& r : init_rags) {
                    if (ridx >= ActiveReplayLift::kMaxRagdollSlots)
                        break;
                    ActiveRagdollSlot slot{};
                    if (attach_runtime::resolve_scene_entity_skeleton(session->schema, r,
                                                                      slot.skel_cache)) {
                        slot.active = true;
                        slot.entity = r;
                        session->ragdoll_slots[ridx++] = std::move(slot);
                    }
                }
            }
        }

        // Collect nearby non-player map entities (Guardians, Walkers, Patrons, Shrines,
        // Mid Boss, Troopers, Neutrals, Turrets, Ragdolls, breakables, and nearby props)
        // into preallocated slots so mid-span re-discovery never reallocates on view thread.
        if (req.include_scene_entities && req.max_scene_entities > 0) {
            const std::size_t max_slots = static_cast<std::size_t>(req.max_scene_entities);
            session->scene_caches.resize(max_slots);
            session->capture.scene_entities.resize(max_slots);
            session->scene_active_count = 0;

            std::vector<std::array<float, 3>> ref_origins;
            ref_origins.reserve(session->caches.size());
            for (const auto& hc : session->caches) {
                float org[3]{};
                if (read_memory(hc.node + session->schema.origin, org, sizeof(org)) &&
                    std::isfinite(org[0]) && std::isfinite(org[1]) && std::isfinite(org[2])) {
                    ref_origins.push_back({org[0], org[1], org[2]});
                }
            }
            std::vector<attach_runtime::SceneEntity> raw_entities;
            if (attach_runtime::walk_scene_entities(entity_system, session->schema, raw_entities)) {
                struct RankedSceneEntity {
                    attach_runtime::SceneEntity ent;
                    std::string kind;
                    int priority = 3;
                    float min_dist_sq = 0.0f;
                };
                std::vector<RankedSceneEntity> ranked;
                ranked.reserve(raw_entities.size());
                for (const auto& ent : raw_entities) {
                    std::string kind;
                    int prio = 3;
                    if (!replay_lift::classify_scene_entity(ent.designer_name, ent.model_path,
                                                            kind, prio)) {
                        continue;
                    }
                    if (kind == "ragdoll" && !req.include_ragdolls)
                        continue;
                    float best_d2 = 0.0f;
                    if (!ref_origins.empty()) {
                        best_d2 = 1e30f;
                        for (const auto& ref : ref_origins) {
                            const float dx = ent.origin[0] - ref[0];
                            const float dy = ent.origin[1] - ref[1];
                            const float dz = ent.origin[2] - ref[2];
                            const float d2 = dx * dx + dy * dy + dz * dz;
                            if (d2 < best_d2)
                                best_d2 = d2;
                        }
                        const float max_r =
                            (prio == 1) ? std::max(req.scene_radius, 4800.0f)
                            : (prio == 2) ? req.scene_radius
                                          : std::min(req.scene_radius, 1800.0f);
                        if (best_d2 > max_r * max_r)
                            continue;
                    }
                    RankedSceneEntity item;
                    item.ent = ent;
                    item.kind = std::move(kind);
                    item.priority = prio;
                    item.min_dist_sq = best_d2;
                    ranked.push_back(std::move(item));
                }
                std::sort(ranked.begin(), ranked.end(),
                          [](const RankedSceneEntity& a, const RankedSceneEntity& b) {
                              if (a.priority != b.priority)
                                  return a.priority < b.priority;
                              return a.min_dist_sq < b.min_dist_sq;
                          });
                const std::size_t cap = std::min<std::size_t>(ranked.size(), max_slots);
                for (std::size_t ri = 0; ri < cap; ++ri) {
                    const auto& item = ranked[ri];
                    ActiveSceneEntity active;
                    active.active = true;
                    active.entity = item.ent;
                    replay_lift::SceneEntityTrack track;
                    track.handle = item.ent.handle;
                    track.entity_index = item.ent.entity_index;
                    track.model_token = item.ent.model;
                    track.kind = item.kind;
                    track.designer_name = item.ent.designer_name;
                    track.model_path = item.ent.model_path;
                    track.priority = item.priority;
                    // Resolve live skeleton on objectives/NPCs/ragdolls/turrets (priorities 1-2).
                    if (item.priority <= 2 &&
                        attach_runtime::resolve_scene_entity_skeleton(session->schema, item.ent,
                                                                      active.skel_cache)) {
                        active.has_skeleton = true;
                        track.has_skeleton = true;
                        track.root_index = active.skel_cache.root_index;
                        track.bone_names.reserve(active.skel_cache.picker->bones.size());
                        track.bone_source_indices.reserve(active.skel_cache.picker->bones.size());
                        for (const auto& b : active.skel_cache.picker->bones) {
                            track.bone_names.emplace_back(b.name);
                            track.bone_source_indices.push_back(b.source_index);
                        }
                    }
                    const std::size_t bone_cap = active.has_skeleton
                        ? std::min<std::size_t>(active.skel_cache.bone_count,
                                                replay_lift::kMaxBones)
                        : 0u;
                    track.frames.resize(static_cast<std::size_t>(req.max_samples));
                    if (bone_cap > 0) {
                        for (auto& f : track.frames)
                            f.transforms.resize(bone_cap);
                    }
                    session->scene_caches[ri] = std::move(active);
                    session->capture.scene_entities[ri] = std::move(track);
                    session->scene_active_count = ri + 1;
                }
            }
        }

        while (gReplayLiftLock.test_and_set(std::memory_order_acquire))
            Sleep(1);
        gReplayLift = std::move(session);
        gReplayLiftLock.clear(std::memory_order_release);
    } catch (...) {
    }
}
// View thread: the replay clock for the weather pass, with the heroes' origins when the
// shot wants hero wakes (a dozen guarded reads).
// Set when this main view published the weather clock; reset at the start of each view.
static bool gWeatherClockPublished = false;
// The Stage session's wall clock (seconds since it began) for this view; 0
// outside a Stage.
static stage::WeatherClock gStageWeatherClock;
static double gStageWeatherWall = 0;

// The clock weather, lens rain and particles follow this view: the replay's,
// or on a Stage (whose demo time never moves) the shot phase while a shot
// plays, else the session wall clock, always running.
struct WeatherFrameClock {
    double time = 0, interval = 0;
    bool playing = false, paused = false, seeking = false;
};
static WeatherFrameClock weather_frame_clock(const DemoState& demo, bool stage,
                                             double shot_phase) noexcept {
    if (!stage)
        return {demo.time, demo.interval, demo.playing, demo.paused, demo.seeking};
    return {stage::weather_time(shot_phase, gStageWeatherWall), stage::kWeatherTickInterval, true,
            false, false};
}

// The authored camera's motion at `phase` for the lens Motion reaction: the path
// at (t - step, t) (forward at the very start), never the presented frames, so
// every render of a shot sees the same motion. `now` is the path at `phase`.
// The step is the lens simulation step (lens_rain::kStepSeconds, 1/120 s).
struct AuthoredMotion {
    float velocity[3]{};
    float angular_velocity[3]{}; // pitch, yaw, roll degrees per second
};
static bool authored_motion(const NativePath& path, double phase, const CameraPose& now,
                            AuthoredMotion& out) noexcept {
    constexpr double kStep = 1.0 / 120.0;
    CameraPose before{}, after = now;
    if (phase >= kStep) {
        if (!path.evaluate(phase - kStep, before))
            return false;
    } else {
        before = now;
        if (!path.evaluate(phase + kStep, after))
            return false;
    }
    for (int i = 0; i < 3; ++i) {
        out.velocity[i] = float((after[i] - before[i]) / kStep);
        out.angular_velocity[i] = float(std::remainder(after[i + 3] - before[i + 3], 360.0) / kStep);
        if (!std::isfinite(out.velocity[i]) || !std::isfinite(out.angular_velocity[i]))
            return false;
    }
    return true;
}

static bool cinema_anchor(std::uint32_t uid, cinema::Anchor anchor, double phase,
                          double out[3]) noexcept;

static void publish_weather_clock(const DemoState& demo, const confetti::Camera& camera,
                                  double shot_phase = -1.0, bool stage = false,
                                  const AuthoredMotion* motion = nullptr) noexcept {
    gWeatherClockPublished = true;
    const WeatherFrameClock clock = weather_frame_clock(demo, stage, shot_phase);
    // Lens rain reads the same clock and the camera this view rendered (with the
    // authored path's motion while a shot plays).
    const float origin[3]{camera.origin.x, camera.origin.y, camera.origin.z};
    const float angles[3]{camera.angles.pitch, camera.angles.yaw, camera.angles.roll};
    lens_rain_runtime::publish_view(clock.time, clock.seeking, origin, angles, shot_phase,
                                    motion ? motion->velocity : nullptr,
                                    motion ? motion->angular_velocity : nullptr);
    // The Post-FX lens warp uses the rendered FOV; grain follows the same clock.
    // Keyframed Optical DOF evaluates against shot_phase during Play/export,
    // Anim timeline time in Stage, and the shot playhead in Replay.
    double dof_time_s = shot_phase;
    if (dof_time_s < 0.0) {
        if (stage) {
            const auto aclock = scene_sandbox_runtime::anim_clock();
            if (aclock.running)
                dof_time_s = aclock.time;
            else if (const auto timeline = editor_scene_anim_snapshot())
                dof_time_s = double(timeline->playhead);
            else
                dof_time_s = 0.0;
        } else {
            const double ph = editor_snapshot().playhead;
            dof_time_s = (std::isfinite(ph) && ph >= 0.0) ? ph : 0.0;
        }
    }
    post_fx_runtime::publish_view(camera.fov, shot_phase, clock.paused, clock.time, dof_time_s);
    // Live Rack Focus for Optical DOF (HDR) outside Play cinematic / export
    // (Play cinematic publishes its own shot-time smoothed rack focus directly).
    if (shot_phase < 0.0) {
        static cinema::RackFocusFilter live_rack_focus;
        static std::uint32_t live_rack_uid = 0;
        static double live_rack_wall = 0.0;
        const double now_wall = now_seconds();
        const double dt = (live_rack_wall > 0.0 && now_wall >= live_rack_wall)
                              ? std::min(0.1, now_wall - live_rack_wall)
                              : 0.0;
        live_rack_wall = now_wall;
        cinema::Settings live_cine{};
        double target[3]{};
        double eval_phase = 0.0;
        if (stage) {
            const auto aclock = scene_sandbox_runtime::anim_clock();
            if (aclock.running)
                eval_phase = aclock.time;
            else if (const auto timeline = editor_scene_anim_snapshot())
                eval_phase = double(timeline->playhead);
        }
        if (editor_cinema_config(live_cine) && live_cine.focus_enabled() &&
            cinema_anchor(live_cine.focus_uid, live_cine.focus_anchor, eval_phase, target)) {
            if (live_cine.focus_uid != live_rack_uid) {
                live_rack_focus.reset();
                live_rack_uid = live_cine.focus_uid;
            }
            const double cam_d[3]{double(camera.origin.x), double(camera.origin.y),
                                  double(camera.origin.z)};
            const double raw_dist =
                cinema::rack_focus_distance(cam_d, target, live_cine.focus_offset);
            const double smooth_dist =
                live_rack_focus.sample(raw_dist, dt, live_cine.focus_smoothing);
            post_fx_runtime::publish_rack_focus(smooth_dist, true);
        } else {
            live_rack_focus.reset();
            live_rack_uid = 0;
            post_fx_runtime::publish_rack_focus(-1.0, false);
        }
    }
    float origins[kEditorRosterPlayers][3];
    std::uint32_t slots[kEditorRosterPlayers];
    std::uint32_t count = 0;
    const auto w2c_heroes = editor_wave2_camera();
    const auto sb_heroes = editor_scene_sandbox_snapshot();
    const bool need_light_mount_heroes =
        sb_heroes && light_mount::has_dynamic_mounts(*sb_heroes);
    if (weather_runtime::wants_heroes() || weather_runtime::hero_pick_active() ||
        need_light_mount_heroes || (w2c_heroes && w2c_heroes->collision_guard())) {
        if (const auto nodes = std::atomic_load(&gHeroNodes)) {
            for (std::uint32_t i = 0; i < nodes->count; ++i) {
                const auto& hero = nodes->heroes[i];
                std::uintptr_t owner = 0;
                if (!read_value(hero.node + nodes->owner, owner) || owner != hero.pawn ||
                    !read_memory(hero.node + nodes->origin, origins[count], sizeof(origins[0])))
                    continue;
                slots[count] = hero.entity_index; // stable per hero, for recorded paths
                ++count;
            }
        }
    }
    weather_runtime::publish_clock(clock.time, clock.interval, clock.playing, clock.paused,
                                   clock.seeking, origins, count, slots, demo.name);
    // Sandbox clips follow the replay while it plays (wall clock otherwise).
    // A Stage shot has no replay: its clips follow the shot phase while a path
    // plays, so fixed-step exports step them once per rendered frame.
    if (stage)
        scene_sandbox_runtime::set_session_clock(shot_phase >= 0 ? shot_phase : 0.0,
                                                 shot_phase >= 0);
    else
        scene_sandbox_runtime::set_session_clock(demo.time,
                                                 demo.playing && !demo.paused && !demo.seeking);
    // The animation timeline follows the shot seconds of a playing path.
    scene_sandbox_runtime::set_shot_clock(shot_phase);
}

static bool read_cstr_seh(const char* src, char* dst, std::size_t cap) noexcept {
    if (!src || !dst || cap < 2)
        return false;
    const auto addr = reinterpret_cast<std::uintptr_t>(src);
    if (addr < 0x10000 || addr > 0x00007fffffffffffULL - cap)
        return false;
    __try {
        for (std::size_t i = 0; i < cap - 1; ++i) {
            const char c = src[i];
            dst[i] = c;
            if (c == '\0')
                return true;
        }
        dst[cap - 1] = '\0';
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        dst[0] = '\0';
        return false;
    }
}

// stream_view: while the live replay stream is attached, report the replay's clock, pause
// state and name instead of the stub demo the engine's player is reading.
static bool read_demo(DemoState& result, bool stream_view = true) noexcept {
    std::uintptr_t demo = 0, table = 0, engine_client = 0, engine_table = 0, globals = 0;
    if (!read_value(gEngine + gEngineLayout.demo_global, demo) || !read_value(demo, table) ||
        table != gEngine + gEngineLayout.demo_table)
        return false;
    auto playing = reinterpret_cast<bool(__fastcall*)(void*)>(gEngine + gEngineLayout.playing);
    result.playing = playing(reinterpret_cast<void*>(demo));
    if (!result.playing)
        return true;
    if (!read_value(gClient + gCompat.engine_client, engine_client) ||
        !read_value(engine_client, engine_table) ||
        engine_table != gEngine + gEngineLayout.engine_table)
        return false;
    auto active = reinterpret_cast<bool(__fastcall*)(void*)>(gEngine + gEngineLayout.active);
    if (!active(reinterpret_cast<void*>(engine_client))) {
        result.playing = false;
        return true;
    }
    result.paused = reinterpret_cast<bool(__fastcall*)(void*)>(gEngine + gEngineLayout.paused)(
        reinterpret_cast<void*>(demo));
    result.engine_paused = result.paused;
    result.seeking = reinterpret_cast<bool(__fastcall*)(void*)>(gEngine + gEngineLayout.seeking)(
        reinterpret_cast<void*>(demo));
    result.tick = reinterpret_cast<int(__fastcall*)(void*)>(gEngine + gEngineLayout.tick)(
        reinterpret_cast<void*>(demo));
    auto name = reinterpret_cast<const char*(__fastcall*)(void*)>(gEngine + gEngineLayout.filename)(
        reinterpret_cast<void*>(engine_client));
    if (!read_cstr_seh(name, result.name, sizeof(result.name)))
        return false;
    if (!read_value(gClient + gCompat.globals, globals))
        return false;
    float current = 0, interval = 0;
    if (!read_value(globals + 0x30, current) || !read_value(globals + 0x54, interval))
        return false;
    if (!std::isfinite(current) || current < 0 || !std::isfinite(interval) || interval < .001f ||
        interval > .2f)
        return false;
    result.time = current;
    if (gCompat.render_fraction) {
        float fraction = 0;
        if (!read_value(globals + gCompat.render_fraction, fraction) ||
            !replay_view_time(result.tick, fraction, interval, result.time))
            return false;
    }
    // While the live replay stream is swapped in, CDemoPlayer counts the stream's demo
    // ticks; the record it executed at its playback tick carries the replay position.
    dolly::replay_stream::win::ActiveClock stream;
    const std::uint32_t playback = static_cast<std::uint32_t>(result.tick);
    const bool streaming =
        result.tick >= 0 && dolly::replay_stream::win::active_clock(playback, stream);
    // What the client has executed, as opposed to the record CDemoPlayer peeked last: the
    // demo player's own tick and the server tick the client's interpolated curtime has
    // actually reached. Keeping executed_server from client curtime (not CDemoPlayer's
    // playback tick) ensures paused seeks wait until client.dll has applied PacketEntities
    // and updated entity transforms before re-pausing.
    if (result.tick >= 0 && current >= 0) {
        const std::uint32_t executed_server =
            static_cast<std::uint32_t>(std::floor(double(current) / double(interval)));
        dolly::replay_stream::win::publish_executed(playback, executed_server);
    }
    // Match time is the replay tick of the executed record. The server pauses the stream
    // (the player keeps running on stall records), and the player only knows the stub's
    // name, so both come from the ring as well.
    if (stream_view && streaming) {
        result.tick = static_cast<int>(stream.replay_tick);
        result.time = stream.replay_time;
        result.paused = result.paused || stream.paused;
        result.idle_record =
            stream.executed && (stream.record.flags & dolly::replay_stream::kRecordIdle) != 0;
        if (stream.replay_name[0])
            std::snprintf(result.name, sizeof(result.name), "%s", stream.replay_name);
        // The render fraction steps with the playback tick, so it pairs with the record
        // executed at that tick (as Classic Replay pairs it with the demo tick).
        float fraction = 0;
        if (gCompat.render_fraction && stream.executed &&
            read_value(globals + gCompat.render_fraction, fraction))
            dolly::replay_stream::stream_view_time(stream.record, playback, fraction, interval,
                                                   result.time);
    }
    result.interval = interval;
    return true;
}
#include "native_minimap_win.hpp"
#include "native_clock_drift_win.hpp"
static bool same_demo(const char* expected, const char* actual) noexcept {
    auto basename = [](const char* s) {
        const char* b = s;
        for (const char* p = s; *p; ++p)
            if (*p == '/' || *p == '\\')
                b = p + 1;
        return b;
    };
    expected = basename(expected);
    actual = basename(actual);
    const auto expected_length = std::strlen(expected);
    const auto actual_length = std::strlen(actual);
    if (expected_length <= 4 || _stricmp(expected + expected_length - 4, ".dem") != 0)
        return false;
    // Preserve dots in custom recording names. Only the selected file's final
    // .dem extension may be omitted by an engine status response.
    return (actual_length == expected_length || actual_length == expected_length - 4) &&
           _strnicmp(expected, actual, actual_length) == 0;
}
// The camera command's session identity against the engine's demo player.
// A selected .dem keeps the exact replay rule. A "stage:<map>" sentinel is a
// live map session: it holds only while the demo player is readable and no
// replay plays, so loading a replay releases the stage camera (fault 12).
static bool session_matches(const char* expected, bool demo_ok, const DemoState& demo) noexcept {
    if (stage::is_name(expected))
        return stage::session_admitted(demo_ok, demo.playing);
    return demo_ok && demo.playing && !demo.seeking && same_demo(expected, demo.name);
}
#include "native_follow_anchor_win.hpp"
#include "native_team_colors_win.hpp"

static void publish_local_pawn_pose(bool stage_session) noexcept {
    static bool last_valid = false;
    if (!gMemory)
        return;
    auto publish_invalid = [&]() noexcept {
        if (!last_valid)
            return;
        LocalPawnPose empty{};
        std::memcpy(empty.magic, "DLYPAWN1", 8);
        empty.abi = kLocalPawnPoseAbi;
        attach_runtime::publish_seqlocked(gMemory + kLocalPawnPoseOffset, empty);
        last_valid = false;
    };
    if (!stage_session) {
        publish_invalid();
        return;
    }
    const auto nodes = std::atomic_load(&gHeroNodes);
    if (!nodes || nodes->count == 0 || !nodes->origin || !nodes->owner) {
        gRosterRefreshRequested.store(true, std::memory_order_release);
        publish_invalid();
        return;
    }
    const std::uint32_t local_handle = stage_local_pawn_handle();
    const attach_runtime::HeroNode* matched = nullptr;
    if (local_handle != 0) {
        const std::uint32_t local_idx = local_handle & 0x7fffu;
        for (std::uint32_t i = 0; i < nodes->count; ++i) {
            const auto& h = nodes->heroes[i];
            if (h.handle == local_handle || (h.entity_index && h.entity_index == local_idx)) {
                matched = &h;
                break;
            }
        }
        if (!matched)
            gRosterRefreshRequested.store(true, std::memory_order_release);
    } else if (nodes->count == 1) {
        matched = &nodes->heroes[0];
    }
    if (!matched) {
        publish_invalid();
        return;
    }
    std::uintptr_t owner = 0;
    float feet[3]{};
    if (!read_value(matched->node + nodes->owner, owner) || owner != matched->pawn ||
        !read_memory(matched->node + nodes->origin, feet, sizeof(feet)) ||
        !std::isfinite(feet[0]) || !std::isfinite(feet[1]) || !std::isfinite(feet[2]) ||
        std::abs(feet[0]) > 1e6f || std::abs(feet[1]) > 1e6f || std::abs(feet[2]) > 1e6f) {
        gRosterRefreshRequested.store(true, std::memory_order_release);
        publish_invalid();
        return;
    }
    LocalPawnPose out{};
    std::memcpy(out.magic, "DLYPAWN1", 8);
    out.abi = kLocalPawnPoseAbi;
    out.flags = kLocalPawnValid;
    out.handle = matched->handle ? matched->handle : local_handle;
    out.origin[0] = double(feet[0]);
    out.origin[1] = double(feet[1]);
    out.origin[2] = double(feet[2]);
    float ang[3]{};
    bool ang_ok = false;
    if (nodes->angles && read_memory(matched->node + nodes->angles, ang, sizeof(ang)) &&
        std::isfinite(ang[0]) && std::isfinite(ang[1]) && std::isfinite(ang[2]) &&
        std::abs(ang[0]) < 1e4f && std::abs(ang[1]) < 1e4f && std::abs(ang[2]) < 1e4f) {
        ang_ok = true;
    } else if (nodes->eye_angles &&
               read_memory(matched->pawn + nodes->eye_angles, ang, sizeof(ang)) &&
               std::isfinite(ang[0]) && std::isfinite(ang[1]) && std::isfinite(ang[2]) &&
               std::abs(ang[0]) < 1e4f && std::abs(ang[1]) < 1e4f && std::abs(ang[2]) < 1e4f) {
        ang_ok = true;
    }
    if (ang_ok) {
        out.angles[0] = ang[0];
        out.angles[1] = ang[1];
        out.angles[2] = ang[2];
        out.flags |= kLocalPawnAnglesValid;
    }
    float view_off[3]{};
    if (nodes->view_offset &&
        read_memory(matched->pawn + nodes->view_offset, view_off, sizeof(view_off)) &&
        std::isfinite(view_off[2]) && view_off[2] > 5.0f && view_off[2] < 200.0f) {
        out.eye_z = view_off[2];
        out.flags |= kLocalPawnEyeZValid;
    }
    attach_runtime::publish_seqlocked(gMemory + kLocalPawnPoseOffset, out);
    last_valid = true;
}

// Self-verifying CParticleCollection layout for Stage Live Hero Take VFX capture.
// Derived dynamically from particles.dll vtable slots 10 (GetDef), 18
// (SetControlPointEntity), 24 (GetControlPointPosition), and 33 (Simulate).
struct LiveParticleOffsets {
    std::uintptr_t coll_vt = 0;
    std::uint32_t def_off = 0;
    std::uint32_t cp_count_off = 0;
    std::uint32_t cp_max_off = 0;
    std::uint32_t cp_map_off = 0;
    std::uint32_t cp_array_off = 0;
    std::uint32_t cp_stride = 0;
    std::uint32_t cp_entity_off = 0;
    bool valid = false;
};
static LiveParticleOffsets gLiveParticleOffsets{};

static std::size_t find_byte_seq(const unsigned char* hay, std::size_t hay_len,
                                 const unsigned char* needle, std::size_t nlen,
                                 std::size_t start = 0) noexcept {
    if (!hay || !needle || nlen == 0 || start + nlen > hay_len)
        return hay_len;
    for (std::size_t i = start; i + nlen <= hay_len; ++i) {
        if (std::memcmp(hay + i, needle, nlen) == 0)
            return i;
    }
    return hay_len;
}

static bool resolve_live_particle_offsets(std::uintptr_t coll_vt, std::uintptr_t pbase,
                                          std::uintptr_t psize) noexcept {
    if (!coll_vt || !pbase || psize < 0x1000)
        return false;
    if (gLiveParticleOffsets.coll_vt == coll_vt)
        return gLiveParticleOffsets.valid;
    if (coll_vt < pbase || coll_vt + 40 * sizeof(std::uintptr_t) > pbase + psize)
        return false;

    std::uintptr_t fn_def = 0, fn_set_ent = 0, fn_cp_pos = 0, fn_sim = 0;
    if (!read_value(coll_vt + 10 * sizeof(std::uintptr_t), fn_def) ||
        !read_value(coll_vt + 18 * sizeof(std::uintptr_t), fn_set_ent) ||
        !read_value(coll_vt + 24 * sizeof(std::uintptr_t), fn_cp_pos) ||
        !read_value(coll_vt + 33 * sizeof(std::uintptr_t), fn_sim))
        return false;
    if (fn_def < pbase || fn_def >= pbase + psize || fn_cp_pos < pbase ||
        fn_cp_pos >= pbase + psize || fn_set_ent < pbase || fn_set_ent >= pbase + psize ||
        fn_sim < pbase || fn_sim >= pbase + psize)
        return false;

    unsigned char b_def[16]{};
    unsigned char b_pos[32]{};
    unsigned char b_ent[112]{};
    unsigned char b_sim[96]{};
    if (!read_memory(fn_def, b_def, sizeof(b_def)) ||
        !read_memory(fn_cp_pos, b_pos, sizeof(b_pos)) ||
        !read_memory(fn_set_ent, b_ent, sizeof(b_ent)) ||
        !read_memory(fn_sim, b_sim, sizeof(b_sim)))
        return false;

    // Slot 10 (GetDef): mov rax, [rcx + def_off]; mov [rdx], rax; mov rax, rdx; ret
    if (!(b_def[0] == 0x48 && b_def[1] == 0x8b && b_def[2] == 0x41 && b_def[4] == 0x48 &&
          b_def[5] == 0x89 && b_def[6] == 0x02 && b_def[7] == 0x48 && b_def[8] == 0x8b &&
          b_def[9] == 0xc2 && b_def[10] == 0xc3)) {
        gLiveParticleOffsets = {coll_vt};
        return false;
    }
    const std::uint32_t def_off = b_def[3];

    // Slot 24 (GetControlPointPosition):
    //   48 8b 81 <cp_map_off:u32>   mov rax, [rcx + cp_map_off]
    //   48 63 d2                    movsxd rdx, edx
    //   0f b6 14 10                 movzx edx, byte [rax + rdx]
    //   48 69 c2 <cp_stride:u32>    imul rax, rdx, cp_stride
    //   48 03 81 <cp_array_off:u32> add rax, [rcx + cp_array_off]
    //   c3                          ret  (Vector m_Position at +0x00)
    if (!(b_pos[0] == 0x48 && b_pos[1] == 0x8b && b_pos[2] == 0x81 && b_pos[7] == 0x48 &&
          b_pos[8] == 0x63 && b_pos[9] == 0xd2 && b_pos[10] == 0x0f && b_pos[11] == 0xb6 &&
          b_pos[12] == 0x14 && b_pos[13] == 0x10 && b_pos[14] == 0x48 && b_pos[15] == 0x69 &&
          b_pos[16] == 0xc2 && b_pos[21] == 0x48 && b_pos[22] == 0x03 && b_pos[23] == 0x81 &&
          b_pos[28] == 0xc3)) {
        gLiveParticleOffsets = {coll_vt};
        return false;
    }
    std::uint32_t cp_map_off = 0, cp_stride = 0, cp_array_off = 0;
    std::memcpy(&cp_map_off, b_pos + 3, 4);
    std::memcpy(&cp_stride, b_pos + 17, 4);
    std::memcpy(&cp_array_off, b_pos + 24, 4);

    // Slot 33 (Simulate): 44 39 8b <cp_count_off:u32>
    const unsigned char pat_cpc[3]{0x44, 0x39, 0x8b};
    const std::size_t p_cpc = find_byte_seq(b_sim, sizeof(b_sim), pat_cpc, 3);
    std::uint32_t cp_count_off = 0;
    if (p_cpc + 7 <= sizeof(b_sim))
        std::memcpy(&cp_count_off, b_sim + p_cpc + 3, 4);

    // Slot 18 (SetControlPointEntity): cp_max_off (3b b9 <u32>) and cp_entity_off (4c 89 41 <u8>)
    const unsigned char pat_max[2]{0x3b, 0xb9};
    const unsigned char pat_ent[3]{0x4c, 0x89, 0x41};
    const std::size_t p_max = find_byte_seq(b_ent, sizeof(b_ent), pat_max, 2);
    const std::size_t p_ent = find_byte_seq(b_ent, sizeof(b_ent), pat_ent, 3, p_max);
    std::uint32_t cp_max_off = 0, cp_entity_off = 0;
    if (p_max + 6 <= sizeof(b_ent))
        std::memcpy(&cp_max_off, b_ent + p_max + 2, 4);
    if (p_ent + 4 <= sizeof(b_ent))
        cp_entity_off = b_ent[p_ent + 3];

    if (def_off < 0x08 || def_off > 0x80 || cp_map_off < 0x100 || cp_map_off > 0x400 ||
        cp_array_off < 0x100 || cp_array_off > 0x400 || cp_stride < 0x80 || cp_stride > 0x200 ||
        cp_count_off < 0x100 || cp_count_off > 0x400) {
        gLiveParticleOffsets = {coll_vt};
        return false;
    }
    if (cp_entity_off < 0x20 || cp_entity_off >= cp_stride)
        cp_entity_off = 0;

    gLiveParticleOffsets = {coll_vt,      def_off,   cp_count_off, cp_max_off,
                            cp_map_off,   cp_array_off, cp_stride, cp_entity_off,
                            true};
    return true;
}

struct ActiveLiveTake {
    live_take::LiveTakeCapture capture;
    attach_runtime::Offsets schema{};
    attach_runtime::Cache cache{};
    bool has_skeleton = false;
    std::vector<std::uintptr_t> baseline_effects;
    std::vector<confetti::ActiveEffect> active_scratch;
    double started_wall = 0.0;
    double next_sample_wall = 0.0;
    bool stopping = false;
    bool cancelled = false;
    bool hit_sample_limit = false;
    bool hit_duration_limit = false;
    bool truncated_by_limit = false;
    std::size_t max_frames = 0;
    std::size_t bone_cap = live_take::kMaxBones;
    std::atomic<bool> needs_rebind{false};
};
static constexpr std::size_t kLiveTakeChunkFrames = 900u;
static constexpr std::size_t kLiveTakeChunkHeadroom = 300u;
static std::atomic_flag gLiveTakeLock = ATOMIC_FLAG_INIT;
static std::shared_ptr<ActiveLiveTake> gLiveTake;
static std::uint64_t gLastLiveTakeStartId = 0;
static std::uint64_t gLastLiveTakeStopId = 0;
static std::mutex gLiveTakeFlushMutex;
// Heap-allocated so ExitProcess / DLL_PROCESS_DETACH never invokes ~std::thread() on a joinable thread.
static std::thread* gLiveTakeFlushThread = nullptr;

static std::filesystem::path live_take_dir() {
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};
    return std::filesystem::path(buf) / L"DeadlockDolly" / L"cache" / L"live_take";
}

static void sample_live_take_view(bool stage_session) noexcept {
    if (!stage_session)
        return;
    if (gLiveTakeLock.test_and_set(std::memory_order_acquire))
        return;
    auto session = gLiveTake;
    if (!session || session->stopping) {
        gLiveTakeLock.clear(std::memory_order_release);
        return;
    }
    const double now = now_seconds();
    const auto& req = session->capture.request;
    const double step = 1.0 / double(std::max(1, req.sample_hz));
    if (session->capture.hero.frame_count >= session->capture.hero.frames.size()) {
        session->stopping = true;
        session->hit_sample_limit = true;
        gLiveTakeLock.clear(std::memory_order_release);
        return;
    }
    const bool due_for_bone =
        session->capture.hero.frame_count == 0 || now >= session->next_sample_wall - 1e-4;
    if (!due_for_bone && !req.capture_vfx) {
        gLiveTakeLock.clear(std::memory_order_release);
        return;
    }
    if (session->capture.hero.frame_count == 0) {
        session->started_wall = now;
        session->next_sample_wall = now;
    }
    const double rel_t = std::max(0.0, now - session->started_wall);

    float hero_origin[3]{};
    float hero_angles[3]{};
    float hero_eye_angles[3]{};
    float hero_eye_z = 0.0f;
    bool have_hero_pos = false;
    bool sampled_hero = false;
    std::uintptr_t local_pawn_ptr = 0;
    std::uint32_t local_handle = 0;

    const std::uint32_t live_local_handle = stage_local_pawn_handle();
    const bool pawn_swapped =
        live_local_handle != 0 && session->has_skeleton &&
        (session->cache.handle & 0x7fffu) != (live_local_handle & 0x7fffu);

    if (!pawn_swapped && session->has_skeleton && session->cache.ready && session->cache.bone_ready) {
        local_pawn_ptr = session->cache.pawn;
        local_handle = session->cache.handle;
        if (read_memory(session->cache.node + session->schema.origin, hero_origin,
                        sizeof(hero_origin)) &&
            read_memory(session->cache.node + session->schema.angles, hero_angles,
                        sizeof(hero_angles)) &&
            std::isfinite(hero_origin[0]) && std::isfinite(hero_origin[1]) &&
            std::isfinite(hero_origin[2]) && std::isfinite(hero_angles[1])) {
            have_hero_pos = true;
        }
        if (due_for_bone) {
            AttachSegment seg{};
            seg.point = AttachPoint::bone;
            AttachSample check{};
            const char* err = nullptr;
            auto& frame = session->capture.hero.frames[session->capture.hero.frame_count];
            const std::uint32_t copy_count = static_cast<std::uint32_t>(
                std::min<std::size_t>(session->cache.bone_count, frame.transforms.size()));
            if (copy_count > 0 && have_hero_pos &&
                attach_runtime::sample(session->schema, session->cache, seg, check, err) &&
                read_memory(session->cache.bone_array, frame.transforms.data(),
                            std::size_t(copy_count) * sizeof(replay_lift::RawBoneTransform)) &&
                attach_runtime::sample(session->schema, session->cache, seg, check, err)) {
                frame.tick = static_cast<int>(session->capture.hero.frame_count);
                frame.time_s = rel_t;
                frame.is_ragdoll = false;
                frame.bone_count = copy_count;
                for (int i = 0; i < 3; ++i) {
                    frame.origin[i] = hero_origin[i];
                    frame.angles[i] = hero_angles[i];
                    hero_eye_angles[i] = float(check.aim[i]);
                    frame.eye_angles[i] = hero_eye_angles[i];
                }
                float view_off[3]{};
                if (session->schema.view_offset &&
                    read_memory(session->cache.pawn + session->schema.view_offset, view_off,
                                sizeof(view_off)) &&
                    std::isfinite(view_off[2]) && view_off[2] > 5.0f && view_off[2] < 200.0f) {
                    hero_eye_z = view_off[2];
                }
                if (session->capture.hero.frame_count < session->capture.eye_z.size())
                    session->capture.eye_z[session->capture.hero.frame_count] = hero_eye_z;
                ++session->capture.hero.frame_count;
                sampled_hero = true;
            } else {
                session->needs_rebind.store(true, std::memory_order_release);
            }
        }
    } else {
        session->needs_rebind.store(true, std::memory_order_release);
    }

    // Sample live ability and shooting particle effects every view frame (zero heap allocs)
    // so short 1-2 frame muzzle flashes and tracers are never missed between 30 Hz bone ticks.
    if (have_hero_pos && req.capture_vfx && !session->active_scratch.empty()) {
        std::uintptr_t pbase = 0, psize = 0;
        const std::size_t n_eff = confetti::api_snapshot_active_effects(
            session->active_scratch.data(), session->active_scratch.size(), &pbase, &psize);
        auto& diag = session->capture.vfx_diag;
        if (n_eff > diag.max_active_seen)
            diag.max_active_seen = static_cast<std::uint32_t>(n_eff);
        for (std::size_t ei = 0; ei < n_eff; ++ei) {
            const std::uintptr_t eff = session->active_scratch[ei].effect;
            const std::uintptr_t coll = session->active_scratch[ei].collection;
            if (eff < 0x10000 || coll < 0x10000)
                continue;
            // Skip pre-existing ambient effects recorded before take start (O(log N)).
            if (std::binary_search(session->baseline_effects.begin(),
                                   session->baseline_effects.end(), eff))
                continue;
            ++diag.new_effects_seen;

            std::uintptr_t coll_vt = 0;
            if (!read_value(coll, coll_vt) ||
                !resolve_live_particle_offsets(coll_vt, pbase, psize))
                continue;
            ++diag.passed_offsets;
            const auto& po = gLiveParticleOffsets;

            std::int32_t cp_count = 0;
            std::uintptr_t cp_map = 0, cp_array = 0;
            if (!read_value(coll + po.cp_count_off, cp_count) || cp_count < 1 || cp_count > 128 ||
                !read_value(coll + po.cp_map_off, cp_map) || cp_map < 0x10000 ||
                !read_value(coll + po.cp_array_off, cp_array) || cp_array < 0x10000)
                continue;

            std::uint8_t slot0 = 0xffu, slot1 = 0xffu;
            if (!read_value(cp_map, slot0) || slot0 == 0xffu ||
                static_cast<std::int32_t>(slot0) >= cp_count)
                continue;
            read_value(cp_map + 1, slot1);

            const std::uintptr_t cp0_addr = cp_array + std::uintptr_t(slot0) * po.cp_stride;
            float cp0[3]{};
            if (!read_memory(cp0_addr, cp0, sizeof(cp0)) || !std::isfinite(cp0[0]) ||
                !std::isfinite(cp0[1]) || !std::isfinite(cp0[2]) || std::abs(cp0[0]) > 1e6f ||
                std::abs(cp0[1]) > 1e6f || std::abs(cp0[2]) > 1e6f)
                continue;
            ++diag.passed_cp0;

            float cp1[3]{};
            bool has_cp1 = false;
            if (slot1 != 0xffu && static_cast<std::int32_t>(slot1) < cp_count) {
                const std::uintptr_t cp1_addr = cp_array + std::uintptr_t(slot1) * po.cp_stride;
                if (read_memory(cp1_addr, cp1, sizeof(cp1)) && std::isfinite(cp1[0]) &&
                    std::isfinite(cp1[1]) && std::isfinite(cp1[2]) && std::abs(cp1[0]) < 1e6f &&
                    std::abs(cp1[1]) < 1e6f && std::abs(cp1[2]) < 1e6f &&
                    (std::abs(cp1[0]) > 1e-3f || std::abs(cp1[1]) > 1e-3f ||
                     std::abs(cp1[2]) > 1e-3f)) {
                    has_cp1 = true;
                }
            }

            // Already tracked? Update duration and append CP key if CP0 or CP1 moved significantly.
            int existing_idx = -1;
            for (std::size_t vi = 0; vi < session->capture.vfx_count; ++vi) {
                if (session->capture.vfx_events[vi].effect_ptr == eff) {
                    existing_idx = static_cast<int>(vi);
                    break;
                }
            }
            if (existing_idx >= 0) {
                auto& ev = session->capture.vfx_events[static_cast<std::size_t>(existing_idx)];
                ev.end_s = rel_t;
                if (ev.key_count < live_take::kMaxVfxKeys) {
                    const auto& prev_k =
                        ev.key_count > 0 ? ev.keys[ev.key_count - 1] : live_take::VfxCpKey{};
                    const float dx = cp0[0] - (ev.key_count > 0 ? prev_k.cp0[0] : ev.cp0[0]);
                    const float dy = cp0[1] - (ev.key_count > 0 ? prev_k.cp0[1] : ev.cp0[1]);
                    const float dz = cp0[2] - (ev.key_count > 0 ? prev_k.cp0[2] : ev.cp0[2]);
                    const float dist2 = dx * dx + dy * dy + dz * dz;
                    float cp1_dist2 = 0.0f;
                    if (has_cp1 && ev.key_count > 0 && prev_k.has_cp1) {
                        const float d1x = cp1[0] - prev_k.cp1[0];
                        const float d1y = cp1[1] - prev_k.cp1[1];
                        const float d1z = cp1[2] - prev_k.cp1[2];
                        cp1_dist2 = d1x * d1x + d1y * d1y + d1z * d1z;
                    }
                    if (ev.key_count == 0 ||
                        (rel_t - prev_k.time_s >= 0.08 &&
                         (dist2 >= 64.0f || cp1_dist2 >= 64.0f))) {
                        auto& dst = ev.keys[ev.key_count++];
                        dst.time_s = static_cast<float>(rel_t);
                        for (int a = 0; a < 3; ++a) {
                            dst.cp0[a] = cp0[a];
                            dst.cp1[a] = has_cp1 ? cp1[a] : 0.0f;
                        }
                        dst.has_cp1 = has_cp1;
                    }
                }
                continue;
            }

            if (session->capture.vfx_count >= session->capture.vfx_events.size())
                continue;

            // Check hero attachment / proximity ownership.
            bool attached = false;
            std::uintptr_t cp0_ent = 0;
            if (po.cp_entity_off && read_value(cp0_addr + po.cp_entity_off, cp0_ent) &&
                cp0_ent != 0) {
                if (cp0_ent == local_pawn_ptr ||
                    ((cp0_ent >> 32) == 0 && static_cast<std::uint32_t>(cp0_ent) == local_handle))
                    attached = true;
            }
            bool owner_match = attached;
            if (!owner_match) {
                std::uintptr_t eff_owner = 0;
                if (read_value(eff + 0x50, eff_owner) && eff_owner != 0) {
                    if (eff_owner == local_pawn_ptr ||
                        ((eff_owner >> 32) == 0 &&
                         static_cast<std::uint32_t>(eff_owner) == local_handle))
                        owner_match = true;
                }
            }
            const float dx = cp0[0] - hero_origin[0];
            const float dy = cp0[1] - hero_origin[1];
            const float dz = cp0[2] - (hero_origin[2] + 48.0f);
            float dist2 = dx * dx + dy * dy + dz * dz;
            if (has_cp1) {
                const float d1x = cp1[0] - hero_origin[0];
                const float d1y = cp1[1] - hero_origin[1];
                const float d1z = cp1[2] - (hero_origin[2] + 48.0f);
                dist2 = std::min(dist2, d1x * d1x + d1y * d1y + d1z * d1z);
            }
            if (!owner_match && dist2 > 600.0f * 600.0f)
                continue;
            ++diag.passed_owner;

            // Resolve .vpcf path via [coll + def_off] -> [ResourceBinding_t + 0x08] -> [+0x00]
            // (verified in resourcesystem.dll GetResourceName: mov rax,[rdx+8]; mov rax,[rax]).
            std::uintptr_t def_handle = 0, name_slot = 0, name_ptr = 0;
            char raw_path[256]{};
            char norm_path[live_take::kVfxPathCap]{};
            if (!read_value(coll + po.def_off, def_handle) || def_handle < 0x10000 ||
                !read_value(def_handle + 0x08, name_slot) || name_slot < 0x10000)
                continue;
            bool got_name = false;
            if (read_value(name_slot, name_ptr) && name_ptr >= 0x10000 &&
                read_cstr_seh(reinterpret_cast<const char*>(name_ptr), raw_path,
                              sizeof(raw_path)) &&
                raw_path[0] != '\0') {
                got_name = true;
            }
            if (!got_name || !live_take::normalize_vpcf_path(raw_path, norm_path, sizeof(norm_path))) {
                char direct_path[256]{};
                if (read_cstr_seh(reinterpret_cast<const char*>(name_slot), direct_path,
                                  sizeof(direct_path)) &&
                    live_take::normalize_vpcf_path(direct_path, norm_path, sizeof(norm_path))) {
                    std::memcpy(raw_path, direct_path, sizeof(raw_path));
                    got_name = true;
                } else {
                    if (!diag.sample_raw_path[0] && got_name && raw_path[0]) {
                        std::snprintf(diag.sample_raw_path, sizeof(diag.sample_raw_path), "%s",
                                      raw_path);
                    }
                    continue;
                }
            }
            if (!diag.sample_raw_path[0] && raw_path[0]) {
                std::snprintf(diag.sample_raw_path, sizeof(diag.sample_raw_path), "%s", raw_path);
            }
            ++diag.passed_path;

            auto& ev = session->capture.vfx_events[session->capture.vfx_count++];
            ev = live_take::LiveVfxEvent{};
            ev.effect_ptr = eff;
            std::memcpy(ev.path, norm_path, sizeof(ev.path));
            ev.start_s = rel_t;
            ev.end_s = rel_t;
            ev.attached_to_hero = attached;
            for (int a = 0; a < 3; ++a) {
                ev.hero_origin[a] = hero_origin[a];
                ev.cp0[a] = cp0[a];
                ev.cp1[a] = has_cp1 ? cp1[a] : 0.0f;
            }
            ev.hero_yaw = hero_angles[1];
            ev.has_cp1 = has_cp1;
            ev.key_count = 1;
            ev.keys[0].time_s = static_cast<float>(rel_t);
            for (int a = 0; a < 3; ++a) {
                ev.keys[0].cp0[a] = cp0[a];
                ev.keys[0].cp1[a] = has_cp1 ? cp1[a] : 0.0f;
            }
            ev.keys[0].has_cp1 = has_cp1;
        }
    }

    if (sampled_hero) {
        session->next_sample_wall = now + step;
    }
    gLiveTakeLock.clear(std::memory_order_release);
}

static bool resolve_live_take_local_skeleton(HMODULE client, const attach_runtime::Offsets& schema,
                                             attach_runtime::Cache& out_cache,
                                             replay_lift::HeroTrack& out_track,
                                             std::string& out_model_path) noexcept {
    if (!client)
        return false;
    std::uintptr_t entity_system = 0;
    std::vector<attach_runtime::PlayerEntity> players;
    if (!attach_runtime::locate_entity_system(client, entity_system) ||
        !attach_runtime::walk_players(entity_system, players) || players.empty())
        return false;

    const std::uint32_t local_handle = stage_local_pawn_handle();
    const std::uint32_t local_idx = local_handle & 0x7fffu;
    const attach_runtime::PlayerEntity* chosen = nullptr;
    if (local_handle != 0) {
        for (const auto& p : players) {
            if (p.handle == local_handle || ((p.handle & 0x7fffu) == local_idx && local_idx != 0)) {
                chosen = &p;
                break;
            }
        }
    }
    if (!chosen && players.size() == 1)
        chosen = &players[0];
    if (!chosen)
        return false;

    AttachTarget target{};
    target.handle = chosen->handle;
    target.entity_id = chosen->handle & 0x7fffu;
    AttachSegment seg{};
    seg.point = AttachPoint::eyes;
    attach_runtime::Cache cache;
    const char* err = nullptr;
    if (!attach_runtime::resolve(client, schema, target, seg, cache, err, true) ||
        !cache.ready || !cache.bone_ready || !cache.picker)
        return false;
    cache.bone_index = cache.root_index;
    out_track.handle = cache.handle;
    out_track.entity_index = cache.entity_index;
    out_track.model_token = cache.model;
    out_track.root_index = cache.root_index;
    char model_buf[256]{};
    if (attach_runtime::read_c_string(cache.name_pointer, model_buf, sizeof(model_buf))) {
        out_model_path = model_buf;
        out_track.model_path = model_buf;
    }
    out_track.bone_names.clear();
    out_track.bone_source_indices.clear();
    out_track.bone_names.reserve(cache.picker->bones.size());
    out_track.bone_source_indices.reserve(cache.picker->bones.size());
    for (const auto& b : cache.picker->bones) {
        out_track.bone_names.emplace_back(b.name);
        out_track.bone_source_indices.push_back(b.source_index);
    }
    out_cache = std::move(cache);
    return true;
}

static void flush_live_take_capture(std::shared_ptr<ActiveLiveTake> session) noexcept {
    if (!session)
        return;
    try {
        if (!session->cancelled && session->capture.hero.frame_count > 0) {
            const auto exe = std::filesystem::path(module_path(nullptr));
            const auto vpk_path =
                exe.parent_path().parent_path().parent_path() / "citadel" / "pak01_dir.vpk";
            std::shared_ptr<vnmclip::ClipLibrary> lib;
            if (std::filesystem::exists(vpk_path)) {
                std::string err;
                lib = vnmclip::ClipLibrary::open(vpk_path, &err);
            }
            if (lib) {
                auto canonicalize = [](std::string p) {
                    std::replace(p.begin(), p.end(), '\\', '/');
                    std::transform(p.begin(), p.end(), p.begin(),
                                   [](unsigned char c) { return char(std::tolower(c)); });
                    if (p.size() > 5 && p.compare(p.size() - 5, 5, ".vmdl") == 0)
                        p += "_c";
                    return p;
                };
                std::vector<std::string> candidates;
                if (!session->capture.request.target_model.empty())
                    candidates.push_back(canonicalize(session->capture.request.target_model));
                if (!session->capture.pawn_model_path.empty()) {
                    std::string pc = canonicalize(session->capture.pawn_model_path);
                    if (candidates.empty() || candidates.front() != pc)
                        candidates.push_back(std::move(pc));
                }
                for (const auto& cand : candidates) {
                    std::vector<std::uint8_t> bytes;
                    rig::ModelResource model;
                    if (lib->read(cand, bytes) &&
                        rig::load_model_resource(bytes.data(), bytes.size(), model)) {
                        // Dense mode solves against pure bind with 256-bone coverage (Stage
                        // evaluates DLYDNS01 directly over bind with kNone attachments).
                        // Editable Pose keys mode solves against the bundled stand-idle base
                        // so sparse keys on Base match 1:1 without double-rotating arms/spine.
                        rig::Skeleton solve_base = model.skeleton;
                        std::size_t solve_cap = 256;
                        float solve_min_deg = 0.25f;
                        if (session->capture.request.solve_against_idle) {
                            solve_cap = 64;
                            solve_min_deg = 0.5f;
                            if (const rig::PresetEntry* preset = rig::find_idle_preset(cand)) {
                                rig::Skeleton idle_skel;
                                if (rig::apply_preset(model.skeleton, rig::preset_bones(*preset),
                                                      preset->count, idle_skel)) {
                                    solve_base = std::move(idle_skel);
                                }
                            }
                        }
                        session->capture.solved_skeleton_path = cand;
                        replay_lift::solve_track_poses(solve_base, session->capture.hero,
                                                       solve_cap, solve_min_deg);
                        break;
                    }
                }
            }
        }
        session->capture.cancelled = session->cancelled;
        session->capture.truncated_by_limit = session->truncated_by_limit;
        if (session->truncated_by_limit && session->capture.error.empty()) {
            char trunc_msg[192]{};
            if (session->hit_duration_limit) {
                std::snprintf(
                    trunc_msg, sizeof(trunc_msg),
                    "Live hero take reached the %.0fs maximum duration limit and was truncated.",
                    session->capture.request.max_duration_s);
            } else {
                std::snprintf(
                    trunc_msg, sizeof(trunc_msg),
                    "Live hero take reached the %d-sample capture limit and was truncated.",
                    session->capture.request.max_samples);
            }
            session->capture.error = trunc_msg;
        }
        const std::string json = live_take::inject_truncated_by_limit_json(
            live_take::serialize_capture_json(session->capture),
            session->capture.truncated_by_limit);
        const std::filesystem::path out_path =
            std::filesystem::u8path(session->capture.request.output_path);
        if (!out_path.parent_path().empty())
            std::filesystem::create_directories(out_path.parent_path());
        const auto tmp_path = out_path.wstring() + L".tmp";
        {
            std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
            ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
            ofs.flush();
        }
        MoveFileExW(tmp_path.c_str(), out_path.wstring().c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    } catch (...) {
    }
}

static void join_live_take_flush() noexcept {
    std::thread* prev = nullptr;
    {
        std::lock_guard<std::mutex> lock(gLiveTakeFlushMutex);
        prev = gLiveTakeFlushThread;
        gLiveTakeFlushThread = nullptr;
    }
    if (prev) {
        if (prev->joinable()) {
            if (prev->get_id() == std::this_thread::get_id())
                prev->detach();
            else
                prev->join();
        }
        delete prev;
    }
}

static void launch_live_take_flush(std::shared_ptr<ActiveLiveTake> session) noexcept {
    if (!session)
        return;
    join_live_take_flush();
    std::thread* flush_thread = nullptr;
    try {
        flush_thread = new std::thread(
            [s = session]() noexcept { flush_live_take_capture(std::move(s)); });
        std::thread* prev = nullptr;
        {
            std::lock_guard<std::mutex> lock(gLiveTakeFlushMutex);
            prev = gLiveTakeFlushThread;
            gLiveTakeFlushThread = flush_thread;
        }
        if (prev) {
            if (prev->joinable()) {
                if (prev->get_id() == std::this_thread::get_id())
                    prev->detach();
                else
                    prev->join();
            }
            delete prev;
        }
        return;
    } catch (...) {
        delete flush_thread;
    }
    flush_live_take_capture(std::move(session));
}

static void cancel_live_take_session() noexcept {
    std::shared_ptr<ActiveLiveTake> cancelled;
    while (gLiveTakeLock.test_and_set(std::memory_order_acquire))
        Sleep(1);
    if (gLiveTake) {
        gLiveTake->stopping = true;
        gLiveTake->cancelled = true;
        cancelled = std::move(gLiveTake);
    }
    gLiveTakeLock.clear(std::memory_order_release);
    cancelled.reset();
    join_live_take_flush();
}

static void remove_stale_capture_ipc_file(const std::filesystem::path& path,
                                          std::uint32_t cur_pid) noexcept {
    try {
        if (path.empty() || !std::filesystem::exists(path))
            return;
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs)
            return;
        std::string text((std::istreambuf_iterator<char>(ifs)),
                         std::istreambuf_iterator<char>());
        ifs.close();
        const std::uint32_t target_pid = replay_lift::parse_target_pid(text);
        if (target_pid == 0 || target_pid == cur_pid ||
            !is_pid_alive(static_cast<DWORD>(target_pid))) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    } catch (...) {
    }
}

static void clear_stale_capture_ipc_files() noexcept {
    const std::uint32_t cur_pid = static_cast<std::uint32_t>(GetCurrentProcessId());
    remove_stale_capture_ipc_file(replay_lift_request_path(), cur_pid);
    const auto take_dir = live_take_dir();
    if (!take_dir.empty()) {
        remove_stale_capture_ipc_file(take_dir / L"start.txt", cur_pid);
        remove_stale_capture_ipc_file(take_dir / L"stop.txt", cur_pid);
    }
}

static void poll_live_take_worker(HMODULE client, double now) noexcept {
    static double last_poll = 0.0;
    if (now - last_poll < 0.05)
        return;
    last_poll = now;

    const auto dir = live_take_dir();
    if (dir.empty())
        return;
    const std::uint32_t cur_pid = static_cast<std::uint32_t>(GetCurrentProcessId());

    // 1. Check for stop/cancel request, chunk growth, or rebind need on an active capture.
    std::shared_ptr<ActiveLiveTake> finished;
    std::shared_ptr<ActiveLiveTake> need_rebind;
    std::shared_ptr<ActiveLiveTake> grow_session;
    std::size_t grow_add = 0;
    std::size_t grow_bone_cap = live_take::kMaxBones;
    attach_runtime::Offsets rebind_schema{};
    {
        live_take::LiveTakeStopRequest stop_req{};
        bool has_stop = false;
        try {
            const auto stop_path = dir / L"stop.txt";
            if (std::filesystem::exists(stop_path)) {
                std::ifstream ifs(stop_path, std::ios::binary);
                if (ifs) {
                    std::string text((std::istreambuf_iterator<char>(ifs)),
                                     std::istreambuf_iterator<char>());
                    ifs.close();
                    const std::uint32_t target_pid = live_take::parse_target_pid(text);
                    if (target_pid != 0 && target_pid != cur_pid) {
                        if (!is_pid_alive(static_cast<DWORD>(target_pid))) {
                            std::error_code rm_ec;
                            std::filesystem::remove(stop_path, rm_ec);
                        }
                    } else {
                        if (live_take::parse_stop_request(text, stop_req)) {
                            stop_req.target_pid = target_pid;
                            if (stop_req.id > gLastLiveTakeStopId) {
                                gLastLiveTakeStopId = stop_req.id;
                                has_stop = true;
                            }
                        }
                        std::error_code rm_ec;
                        std::filesystem::remove(stop_path, rm_ec);
                    }
                }
            }
        } catch (...) {
        }

        while (gLiveTakeLock.test_and_set(std::memory_order_acquire))
            Sleep(1);
        if (gLiveTake) {
            const bool matched_stop = has_stop && stop_req.id == gLiveTake->capture.request.id;
            const double max_dur =
                (gLiveTake->capture.request.max_duration_s >= live_take::kMinMaxDurationSeconds &&
                 gLiveTake->capture.request.max_duration_s <= live_take::kMaxMaxDurationSeconds)
                    ? gLiveTake->capture.request.max_duration_s
                    : live_take::kDefaultMaxDurationSeconds;
            const bool timed_out =
                (gLiveTake->started_wall > 0.0 && (now - gLiveTake->started_wall) > max_dur);
            if (matched_stop || gLiveTake->stopping || timed_out) {
                gLiveTake->stopping = true;
                gLiveTake->cancelled = matched_stop && stop_req.cancel;
                if (!gLiveTake->cancelled &&
                    (gLiveTake->hit_sample_limit || (!matched_stop && timed_out))) {
                    gLiveTake->truncated_by_limit = true;
                    gLiveTake->hit_duration_limit = timed_out && !gLiveTake->hit_sample_limit;
                }
                finished = std::move(gLiveTake);
            } else {
                if (gLiveTake->needs_rebind.exchange(false, std::memory_order_acq_rel)) {
                    need_rebind = gLiveTake;
                    rebind_schema = gLiveTake->schema;
                }
                const std::size_t cur_size = gLiveTake->capture.hero.frames.size();
                if (cur_size < gLiveTake->max_frames &&
                    gLiveTake->capture.hero.frame_count + kLiveTakeChunkHeadroom >= cur_size) {
                    grow_session = gLiveTake;
                    grow_add = std::min<std::size_t>(kLiveTakeChunkFrames,
                                                     gLiveTake->max_frames - cur_size);
                    grow_bone_cap = gLiveTake->bone_cap;
                }
            }
        }
        gLiveTakeLock.clear(std::memory_order_release);
    }

    if (finished) {
        launch_live_take_flush(std::move(finished));
    }
    if (grow_session && grow_add > 0) {
        try {
            std::vector<replay_lift::HeroBoneFrame> chunk(grow_add);
            for (auto& f : chunk)
                f.transforms.resize(grow_bone_cap);
            while (gLiveTakeLock.test_and_set(std::memory_order_acquire))
                Sleep(1);
            if (gLiveTake == grow_session && !gLiveTake->stopping) {
                const std::size_t cur_size = gLiveTake->capture.hero.frames.size();
                const std::size_t room =
                    cur_size < gLiveTake->max_frames ? (gLiveTake->max_frames - cur_size) : 0u;
                const std::size_t take = std::min(chunk.size(), room);
                for (std::size_t i = 0; i < take; ++i)
                    gLiveTake->capture.hero.frames.push_back(std::move(chunk[i]));
                gLiveTake->capture.eye_z.resize(gLiveTake->capture.hero.frames.size(), 0.0f);
            }
            gLiveTakeLock.clear(std::memory_order_release);
        } catch (...) {
        }
    }
    if (need_rebind && client) {
        attach_runtime::Cache fresh_cache;
        replay_lift::HeroTrack fresh_track;
        std::string fresh_model;
        if (resolve_live_take_local_skeleton(client, rebind_schema, fresh_cache, fresh_track,
                                             fresh_model)) {
            while (gLiveTakeLock.test_and_set(std::memory_order_acquire))
                Sleep(1);
            if (gLiveTake == need_rebind && !gLiveTake->stopping) {
                gLiveTake->cache = std::move(fresh_cache);
                gLiveTake->has_skeleton = true;
                if (gLiveTake->capture.hero.frame_count == 0) {
                    gLiveTake->capture.pawn_model_path = fresh_model;
                    gLiveTake->capture.hero.handle = fresh_track.handle;
                    gLiveTake->capture.hero.entity_index = fresh_track.entity_index;
                    gLiveTake->capture.hero.model_token = fresh_track.model_token;
                    gLiveTake->capture.hero.model_path = fresh_track.model_path;
                    gLiveTake->capture.hero.root_index = fresh_track.root_index;
                    gLiveTake->capture.hero.bone_names = std::move(fresh_track.bone_names);
                    gLiveTake->capture.hero.bone_source_indices =
                        std::move(fresh_track.bone_source_indices);
                }
            }
            gLiveTakeLock.clear(std::memory_order_release);
        }
    }

    // 2. Check for a new start request.
    const auto start_path = dir / L"start.txt";
    try {
        if (!std::filesystem::exists(start_path))
            return;
        std::ifstream ifs(start_path, std::ios::binary);
        if (!ifs)
            return;
        std::string text((std::istreambuf_iterator<char>(ifs)),
                         std::istreambuf_iterator<char>());
        ifs.close();
        live_take::LiveTakeStartRequest req;
        const bool parsed = live_take::parse_start_request(text, req);
        req.target_pid = live_take::parse_target_pid(text);
        req.max_duration_s = live_take::parse_max_duration_s(text);
        if (req.target_pid != 0 && req.target_pid != cur_pid) {
            if (!is_pid_alive(static_cast<DWORD>(req.target_pid))) {
                std::error_code rm_ec;
                std::filesystem::remove(start_path, rm_ec);
            }
            return;
        }
        {
            std::error_code rm_ec;
            std::filesystem::remove(start_path, rm_ec);
        }
        if (!parsed || req.id <= gLastLiveTakeStartId)
            return;
        gLastLiveTakeStartId = req.id;

        auto session = std::make_shared<ActiveLiveTake>();
        session->capture.request = req;

        EditorAttachConfig attach_cfg{};
        if (editor_attach_config(attach_cfg)) {
            session->schema = attach_runtime::offsets_from(attach_cfg);
        } else if (req.has_offsets) {
            session->schema.scene_node = req.offsets[0];
            session->schema.owner = req.offsets[1];
            session->schema.origin = req.offsets[2];
            session->schema.angles = req.offsets[3];
            session->schema.view_offset = req.offsets[4];
            session->schema.eye_angles = req.offsets[5];
            session->schema.child = req.offsets[6];
            session->schema.sibling = req.offsets[7];
        } else {
            session->capture.error = "Attach offsets unavailable for live hero take.";
            session->stopping = true;
            launch_live_take_flush(std::move(session));
            return;
        }

        const int cap_from_duration = static_cast<int>(
            std::ceil(req.max_duration_s * double(std::max(1, req.sample_hz)))) + req.sample_hz;
        const std::size_t max_f = static_cast<std::size_t>(
            std::clamp(std::min(req.max_samples, std::max(1, cap_from_duration)),
                       1, live_take::kMaxSamples));
        session->capture.request.max_samples = static_cast<int>(max_f);
        session->max_frames = max_f;

        if (client && resolve_live_take_local_skeleton(client, session->schema, session->cache,
                                                       session->capture.hero,
                                                       session->capture.pawn_model_path)) {
            session->has_skeleton = true;
            if (session->cache.bone_count > 0) {
                session->bone_cap = std::min<std::size_t>(
                    static_cast<std::size_t>(session->cache.bone_count), live_take::kMaxBones);
            }
        } else {
            session->needs_rebind.store(true, std::memory_order_release);
        }

        // Pre-allocate only the first chunk (<= 900 frames, ~4-7 MB) and reserve the outer
        // vector up to max_f so subsequent off-lock chunk growth moves pointers with zero
        // reallocation and the view callback never allocates.
        const std::size_t init_f = std::min<std::size_t>(max_f, kLiveTakeChunkFrames);
        session->capture.hero.frames.reserve(max_f);
        session->capture.hero.frames.resize(init_f);
        for (auto& f : session->capture.hero.frames)
            f.transforms.resize(session->bone_cap);
        session->capture.eye_z.reserve(max_f);
        session->capture.eye_z.assign(init_f, 0.0f);
        session->capture.vfx_events.resize(live_take::kMaxVfxEvents);

        // Preallocate active scratch and snapshot pre-existing ambient effects off-view-thread.
        if (req.capture_vfx) {
            session->active_scratch.resize(live_take::kMaxBaselineEffects);
            const std::size_t bn = confetti::api_snapshot_active_effects(
                session->active_scratch.data(), session->active_scratch.size());
            session->baseline_effects.reserve(bn);
            for (std::size_t i = 0; i < bn; ++i)
                session->baseline_effects.push_back(session->active_scratch[i].effect);
            std::sort(session->baseline_effects.begin(), session->baseline_effects.end());
            session->capture.vfx_diag.baseline_count = static_cast<std::uint32_t>(bn);
        }

        while (gLiveTakeLock.test_and_set(std::memory_order_acquire))
            Sleep(1);
        gLiveTake = std::move(session);
        gLiveTakeLock.clear(std::memory_order_release);
    } catch (...) {
    }
}

static bool pose_valid(const CameraPose& p) noexcept {
    for (double v : p)
        if (!std::isfinite(v) || std::abs(v) > 1e8)
            return false;
    return p[6] >= .25 && p[6] <= 8;
}

// Cinematography target: the world anchor of placed object `uid` at shot time
// `phase`. The animated move position wins over the placed one; a character
// aims at its live posed bone offset (head, upper spine or pelvis relative to
// the published root) added to `position`, so posed bones stay exact when the
// runtime clock matches `phase` and still follow `phase`-evaluated move keys
// when the timeline is paused. Reads only decoded editor snapshots (atomic
// loads) and `rig_info` (short non-nested mutex, no IPC).
static bool cinema_anchor(std::uint32_t uid, cinema::Anchor anchor, double phase,
                          double out[3]) noexcept {
    if (cinema::is_replay_hero_uid(uid)) {
        const std::uint32_t entity_index = cinema::replay_hero_entity_index(uid);
        if (const auto nodes = std::atomic_load(&gHeroNodes)) {
            for (std::uint32_t i = 0; i < nodes->count; ++i) {
                const auto& hero = nodes->heroes[i];
                if (hero.entity_index != entity_index)
                    continue;
                std::uintptr_t owner = 0;
                float origin[3]{};
                if (!read_value(hero.node + nodes->owner, owner) || owner != hero.pawn ||
                    !read_memory(hero.node + nodes->origin, origin, sizeof(origin)))
                    return false;
                out[0] = double(origin[0]);
                out[1] = double(origin[1]);
                out[2] = double(origin[2]) + cinema::anchor_offset_z(anchor);
                return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
            }
        }
        return false;
    }
    const auto scene = editor_scene_sandbox_snapshot();
    const auto* item = scene && uid ? scene->find(uid) : nullptr;
    if (!item)
        return false;
    double position[3]{item->position[0], item->position[1], item->position[2]};
    double scale = item->scale;
    if (const auto timeline = editor_scene_anim_snapshot()) {
        anim::MoveSample moved{};
        if (anim::evaluate_move(*timeline, uid, phase, moved)) {
            for (int i = 0; i < 3; ++i)
                position[i] = moved.position[i];
            scale = moved.scale;
        }
    }
    if (item->rig() && anchor != cinema::Anchor::Origin) {
        if (const auto info = scene_sandbox_runtime::rig_info(uid);
            info && !info->classes.empty() &&
            info->world_origins.size() >= info->classes.size() * 3) {
            const auto role = anchor == cinema::Anchor::Head    ? rig::Role::Head
                              : anchor == cinema::Anchor::Chest ? rig::Role::Spine
                                                                : rig::Role::Pelvis;
            std::size_t best = info->classes.size();
            for (std::size_t i = 0; i < info->classes.size(); ++i) {
                const auto& c = info->classes[i];
                if (c.role != role || c.helper || c.rank != 0)
                    continue;
                // The chest is the top of the spine chain; head and pelvis
                // take the root-most bone of their role.
                if (best == info->classes.size() ||
                    (role == rig::Role::Spine ? c.chain > info->classes[best].chain
                                              : c.chain < info->classes[best].chain))
                    best = i;
            }
            if (best < info->classes.size()) {
                bool finite = true;
                for (int i = 0; i < 3; ++i) {
                    const double bone = info->world_origins[best * 3 + std::size_t(i)];
                    // Against the object's own solved position (not the
                    // rig's world root), so the animator's Root offset stays.
                    const double root = info->object_position[i];
                    out[i] = position[i] + (bone - root);
                    finite = finite && std::isfinite(bone) && std::isfinite(root) &&
                             std::isfinite(out[i]);
                }
                if (finite)
                    return true;
            }
        }
        position[2] += cinema::anchor_offset_z(anchor) * scale;
    }
    for (int i = 0; i < 3; ++i)
        out[i] = position[i];
    return true;
}

// Shared Collision Guard (XG-L3-04): guards against map floors/walls plus
// live Replay heroes and visible placed Stage characters/props. Characters use
// a two-zone capsule (torso + tight head/face capsule with a near-clip safety
// margin) so free-camera flight and shots can frame tight face close-ups
// without ever clipping into a hero's nose, eyeballs, or tongue.
static void apply_wave2_collision_guard(double xyz_d[3], const wave2::CameraExt& w2cam) noexcept {
    float floor_z = 0.0f;
    const bool has_floor = weather_runtime::ground_height_at(
        float(xyz_d[0]), float(xyz_d[1]), float(xyz_d[2]), floor_z);
    const auto probe = weather_runtime::surface_probe_result();
    double hit_pos[3]{};
    double hit_n[3]{};
    bool has_wall = false;
    if (probe.valid) {
        hit_pos[0] = probe.world_pos[0];
        hit_pos[1] = probe.world_pos[1];
        hit_pos[2] = probe.world_pos[2];
        const double dx = xyz_d[0] - hit_pos[0];
        const double dy = xyz_d[1] - hit_pos[1];
        const double dz = xyz_d[2] - hit_pos[2];
        const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len > 1e-4 && len < double(w2cam.collision_cushion) * 2.0) {
            hit_n[0] = dx / len;
            hit_n[1] = dy / len;
            hit_n[2] = dz / len;
            has_wall = true;
        }
    }
    if (has_floor || has_wall) {
        wave2::apply_camera_collision_guard(xyz_d, double(floor_z), has_floor,
                                            has_wall ? hit_pos : nullptr,
                                            has_wall ? hit_n : nullptr, w2cam.collision_cushion,
                                            w2cam.floor_clearance);
    }
    wave2::CollisionCapsule caps[scene_sandbox::kMaxItems * 2 + 24]{};
    std::size_t cap_n = 0;
    auto push_hero_capsules = [&](double x, double y, double z, double sc) {
        if (cap_n + 2 > std::size(caps))
            return;
        // Torso/legs + tighter head/face capsule so close-up portraits stay outside the face.
        caps[cap_n++] = {x, y, z, z + 58.0 * sc, 15.5 * sc};
        caps[cap_n++] = {x, y, z + 58.0 * sc, z + 82.0 * sc, 9.5 * sc};
    };
    float live_h[12][3]{};
    const std::uint32_t live_n = weather_runtime::live_hero_origins(live_h, 12u);
    for (std::uint32_t hi = 0; hi < live_n; ++hi)
        push_hero_capsules(double(live_h[hi][0]), double(live_h[hi][1]), double(live_h[hi][2]), 1.0);
    if (const auto sb = editor_scene_sandbox_snapshot()) {
        const std::uint32_t sn = (std::min)(sb->count, std::uint32_t(scene_sandbox::kMaxItems));
        for (std::uint32_t si = 0; si < sn; ++si) {
            const auto& it = sb->items[si];
            if (!it.visible() || (it.flags & scene_sandbox::kRowLight) || it.fog_volume() || it.plume())
                continue;
            const double sc = std::clamp(double(it.scale > 0.0f ? it.scale : 1.0f), 0.2, 8.0);
            if (it.rig()) {
                push_hero_capsules(double(it.position[0]), double(it.position[1]),
                                   double(it.position[2]), sc);
            } else if (cap_n < std::size(caps)) {
                caps[cap_n++] = {double(it.position[0]), double(it.position[1]),
                                 double(it.position[2]), double(it.position[2]) + 48.0 * sc,
                                 20.0 * sc};
            }
        }
    }
    if (cap_n > 0) {
        // Face-safe clearance tracks near_clip so camera lenses stop cleanly ahead of the nose
        // even when map Wall cushion is large.
        const double near_margin = std::clamp(double(w2cam.near_clip), 1.0, 12.0) + 3.5;
        const double model_cushion =
            (std::max)(near_margin, (std::min)(double(w2cam.collision_cushion) * 0.35, 9.0));
        wave2::apply_camera_model_collision_guard(xyz_d, caps, cap_n, model_cushion);
    }
}

// Per-mode kinematic tracker for D1-2 Unified Physical Camera Shake.
// Computes ground_speed and camera-local acceleration filtered through
// PhysicalSpringFilter with zero heap allocations.
struct PhysicalShakeTracker {
    cinema::PhysicalSpringFilter spring{};
    double prev_pos[3]{};
    double prev_vel[3]{};
    double prev_t = -1.0;
    bool have_pos = false;
    bool have_vel = false;
    std::uint32_t mode_tag = 0;

    void reset() noexcept {
        spring.reset();
        have_pos = false;
        have_vel = false;
        prev_t = -1.0;
        mode_tag = 0;
        for (int i = 0; i < 3; ++i) {
            prev_pos[i] = 0.0;
            prev_vel[i] = 0.0;
        }
    }

    bool apply(const phys_shake_wire::Config& cfg, std::uint32_t mode_bit, double eval_t,
               double dt_hint, double fov_deg, double xyz[3], double pyr[3]) noexcept {
        if (!cfg.physical_mode || !cfg.active() || (cfg.apply_mask & mode_bit) == 0u ||
            !std::isfinite(eval_t)) {
            reset();
            return false;
        }
        if (mode_tag != mode_bit) {
            reset();
            mode_tag = mode_bit;
        }
        double dt = (std::isfinite(dt_hint) && dt_hint >= 0.0 && dt_hint <= 0.5) ? dt_hint : 0.0;
        if (prev_t >= 0.0) {
            const double delta_t = eval_t - prev_t;
            if (delta_t < -1e-4 || delta_t > 0.5) {
                spring.reset();
                have_pos = false;
                have_vel = false;
            } else if (delta_t > 1e-6) {
                dt = delta_t;
            } else {
                dt = 0.0;
            }
        }
        prev_t = eval_t;

        double ground_speed = 0.0;
        double accel_local[3]{0.0, 0.0, 0.0};
        if (have_pos && dt > 1e-4 && dt <= 0.5) {
            const double vel[3] = {
                (xyz[0] - prev_pos[0]) / dt,
                (xyz[1] - prev_pos[1]) / dt,
                (xyz[2] - prev_pos[2]) / dt,
            };
            ground_speed = std::hypot(vel[0], vel[1]);
            if (have_vel) {
                const double acc_world[3] = {
                    (vel[0] - prev_vel[0]) / dt,
                    (vel[1] - prev_vel[1]) / dt,
                    (vel[2] - prev_vel[2]) / dt,
                };
                double fwd[3]{}, right[3]{}, up[3]{};
                cinema::angle_vectors(pyr[0], pyr[1], pyr[2], fwd, right, up);
                const double raw_local[3] = {
                    acc_world[0] * right[0] + acc_world[1] * right[1] + acc_world[2] * right[2],
                    acc_world[0] * fwd[0] + acc_world[1] * fwd[1] + acc_world[2] * fwd[2],
                    acc_world[0] * up[0] + acc_world[1] * up[1] + acc_world[2] * up[2],
                };
                spring.step(raw_local, dt, cfg.weight_kg, accel_local);
            }
            for (int i = 0; i < 3; ++i)
                prev_vel[i] = vel[i];
            have_vel = true;
        } else if (have_pos && dt == 0.0) {
            const double zero_acc[3]{0.0, 0.0, 0.0};
            spring.step(zero_acc, 0.0, cfg.weight_kg, accel_local);
        }
        for (int i = 0; i < 3; ++i)
            prev_pos[i] = xyz[i];
        have_pos = true;

        const auto sample =
            cinema::evaluate_physical_shake(cfg, eval_t, fov_deg, ground_speed, accel_local);
        cinema::apply_shake(xyz, pyr, sample);
        return true;
    }
};

static PhysicalShakeTracker gPathPhysShake;
static PhysicalShakeTracker gFreecamPhysShake;
static PhysicalShakeTracker gSpectatePhysShake;
static PhysicalShakeTracker gPreviewPhysShake;
static PhysicalShakeTracker gPipPhysShake;
static pov_smooth::CausalState gPovCausalState;

static int infer_ability_slot_from_name(const char* name) noexcept {
    if (!name || !name[0])
        return 0;
    if (attach_runtime::str_contains_ci(name, "ability4") ||
        attach_runtime::str_contains_ci(name, "ability_4") ||
        attach_runtime::str_contains_ci(name, "ultimate") ||
        attach_runtime::str_contains_ci(name, "_ult") ||
        attach_runtime::str_contains_ci(name, "guided_owl") ||
        attach_runtime::str_contains_ci(name, "owl") ||
        attach_runtime::str_contains_ci(name, "black_hole") ||
        attach_runtime::str_contains_ci(name, "snipe") ||
        attach_runtime::str_contains_ci(name, "assassinate") ||
        attach_runtime::str_contains_ci(name, "hyper_beam") ||
        attach_runtime::str_contains_ci(name, "missile_barrage") ||
        attach_runtime::str_contains_ci(name, "soul_exchange") ||
        attach_runtime::str_contains_ci(name, "goo_ball"))
        return 4;
    if (attach_runtime::str_contains_ci(name, "ability3") ||
        attach_runtime::str_contains_ci(name, "ability_3") ||
        attach_runtime::str_contains_ci(name, "hook") ||
        attach_runtime::str_contains_ci(name, "sleep") ||
        attach_runtime::str_contains_ci(name, "snare") ||
        attach_runtime::str_contains_ci(name, "swap") ||
        attach_runtime::str_contains_ci(name, "kudzu") ||
        attach_runtime::str_contains_ci(name, "malice") ||
        attach_runtime::str_contains_ci(name, "turret"))
        return 3;
    if (attach_runtime::str_contains_ci(name, "ability2") ||
        attach_runtime::str_contains_ci(name, "ability_2") ||
        attach_runtime::str_contains_ci(name, "grenade") ||
        attach_runtime::str_contains_ci(name, "nade") ||
        attach_runtime::str_contains_ci(name, "cube") ||
        attach_runtime::str_contains_ci(name, "flask") ||
        attach_runtime::str_contains_ci(name, "bat") ||
        attach_runtime::str_contains_ci(name, "trap") ||
        attach_runtime::str_contains_ci(name, "bell"))
        return 2;
    if (attach_runtime::str_contains_ci(name, "ability1") ||
        attach_runtime::str_contains_ci(name, "ability_1") ||
        attach_runtime::str_contains_ci(name, "arrow") ||
        attach_runtime::str_contains_ci(name, "stake") ||
        attach_runtime::str_contains_ci(name, "bomb") ||
        attach_runtime::str_contains_ci(name, "dagger") ||
        attach_runtime::str_contains_ci(name, "card") ||
        attach_runtime::str_contains_ci(name, "fireball") ||
        attach_runtime::str_contains_ci(name, "slash") ||
        attach_runtime::str_contains_ci(name, "orb") ||
        attach_runtime::str_contains_ci(name, "spear") ||
        attach_runtime::str_contains_ci(name, "bolt") ||
        attach_runtime::str_contains_ci(name, "knife") ||
        attach_runtime::str_contains_ci(name, "rocket") ||
        attach_runtime::str_contains_ci(name, "missile") ||
        attach_runtime::str_contains_ci(name, "lance"))
        return 1;
    return 0;
}

// The shot's Look-At, procedural Shake and Rack Focus on an evaluated camera
// at shot time `time` (Anim Camera Lock and the camera-preview PiP share it).
static void shape_with_cinema(const cinema::Settings& cine, double time, CameraPose& pose,
                              double& focus_override, double fov_deg = 90.0,
                              bool is_pip = false) noexcept {
    double xyz_d[3]{pose[0], pose[1], pose[2]};
    double pyr[3]{pose[3], pose[4], pose[5]};
    double target[3]{};
    if (cine.look_at_enabled() &&
        cinema_anchor(cine.look_at_uid, cine.look_at_anchor, time, target)) {
        for (int i = 0; i < 3; ++i)
            target[i] += cine.look_at_offset[std::size_t(i)];
        cinema::apply_look_at(xyz_d, pyr, target, cine.look_at_weight);
    }
    const auto phys_cfg = editor_phys_shake_config();
    if (phys_cfg.physical_mode) {
        auto& tracker = is_pip ? gPipPhysShake : gPreviewPhysShake;
        tracker.apply(phys_cfg, phys_shake_wire::kApplyPreview, time, 1.0 / 60.0, fov_deg, xyz_d,
                      pyr);
    } else {
        (is_pip ? gPipPhysShake : gPreviewPhysShake).reset();
        if (cine.shake_enabled())
            cinema::apply_shake(xyz_d, pyr, cinema::evaluate_shake_at(cine, time));
    }
    if (const auto w2cam = editor_wave2_camera()) {
        if (w2cam->mod_count > 0)
            wave2::apply_camera_modifiers(*w2cam, time, xyz_d, pyr);
        if (w2cam->collision_guard())
            apply_wave2_collision_guard(xyz_d, *w2cam);
    }
    CameraPose shaped = pose;
    for (int i = 0; i < 3; ++i) {
        shaped[std::size_t(i)] = xyz_d[i];
        shaped[std::size_t(i) + 3] = pyr[i];
    }
    if (pose_valid(shaped))
        pose = shaped;
    if (cine.focus_enabled() && cinema_anchor(cine.focus_uid, cine.focus_anchor, time, target)) {
        const double cam[3]{pose[0], pose[1], pose[2]};
        focus_override = cinema::rack_focus_distance(cam, target, cine.focus_offset);
    }
}

// Called only after the game's complete SetUpView and before its matrices.
// No IPC reads, disk work, parser, sleeps or blocking request is allowed here.
static void on_view(void* self, std::uintptr_t caller) noexcept {
    static thread_local bool entered = false;
    if (entered)
        return;
    entered = true;
    struct Exit {
        bool& flag;
        ~Exit() { flag = false; }
    } exit{entered};
    ++gHookCalls;
    std::uintptr_t table = 0;
    if (caller != gClient + gCompat.caller ||
        !read_value(reinterpret_cast<std::uintptr_t>(self), table) ||
        table != gClient + gCompat.view_table)
        return;
    // The engine's SetUpView threading is not established. The statics below,
    // gEffects, gRenderAttach and the command acknowledgement assume one
    // callback; a concurrent main view keeps the game's camera for that view.
    bool idle = false;
    if (!gMainViewBusy.compare_exchange_strong(idle, true, std::memory_order_acquire,
                                               std::memory_order_relaxed)) {
        gMainViewOverlaps.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    struct Admission {
        ~Admission() { gMainViewBusy.store(false, std::memory_order_release); }
    } admission;
    // Scene sandbox: reconcile the editor's placed lights and stock props on
    // the same admitted game/render thread. It never blocks: model loads run on
    // the sandbox worker and only ready handles reach the engine here. It runs
    // on every way out of this view, after the shot clock, the session clock
    // and the final camera below are published for this frame and before the
    // game renders it: the timeline, cloth and Look at camera evaluate the
    // frame being rendered (no one-frame lag, and frame 0 of each pass at the
    // pass's own start time).
    // Stage FX cues follow the clock that tick just advanced, on the same
    // thread as the classic camera particles.
    struct TickSandbox {
        bool paused_replay = false;
        double wall_dt = 0.0;
        ~TickSandbox() {
            scene_sandbox_runtime::tick_on_game_thread();
            const auto clock = scene_sandbox_runtime::anim_clock();
            // While paused in Replay mode, Source 2 holds gpGlobals->frametime
            // at zero; step Dolly's FX preview and Anim-driven cues on wall_dt
            // unless a replay take/playback is actively moving the game clock.
            const bool step_paused = paused_replay && !clock.replay && !clock.shot;
            stage_fx_runtime::on_frame(
                clock.time,
                clock.active && clock.fx_active,
                gDemoSeeking.load(std::memory_order_relaxed),
                step_paused,
                wall_dt);
        }
    } tick_sandbox;
    gWeatherClockPublished = false;
    auto view = reinterpret_cast<std::uintptr_t>(self) + 0x10;
    // Sandbox characters with Look at camera aim at the camera this view
    // finally renders from (the game's, a held shot or a playing path), so
    // hand it over on every way out, before the sandbox tick above reads it
    // (declared later, so destroyed first).
    struct PublishViewCamera {
        std::uintptr_t view;
        ~PublishViewCamera() {
            float xyz[3]{}, ang[3]{};
            if (read_memory(view + 0x4a0, xyz, sizeof(xyz))) {
                const double position[3] = {xyz[0], xyz[1], xyz[2]};
                if (read_memory(view + 0x4b8, ang, sizeof(ang))) {
                    const double angles[3] = {ang[0], ang[1], ang[2]};
                    scene_sandbox_runtime::set_view_camera(position, angles);
                } else {
                    scene_sandbox_runtime::set_view_camera(position);
                }
            }
        }
    } publish_view_camera{view};
    static std::uint32_t seen = 0;
    static double phase = 0, play_base = 0, anchor = 0, real_anchor = 0, last_game = 0,
                  last_real = 0, largest_interval = 0;
    static int last_tick = 0;
    static std::uint64_t frames = 0;
    static bool started = false, completed = false, last_idle_record = false;
    static CameraPose manual_pose{}, displayed_pose{};
    static bool displayed_valid = false;
    // Lens pinning: the game's spectator view animates its FOV with the
    // watched player, so deriving Dolly's FOV from the live view each frame
    // made the free camera follow those transitions. Capture the handoff lens
    // once per camera ownership and reuse it until the camera is released.
    static double pinned_fov = 0, pinned_aspect = 0;
    static bool lens_pinned = false;
    static unsigned fault = 0;
    static unsigned first_fault_code = 0;
    static unsigned first_fault_effect_error = 0;
    static char first_fault_message[192]{};
    static std::uint32_t previous_mode = 0;
    // Stage sessions (no replay) time Play from QPC or the fixed-step counter.
    static stage::Clock stage_clock;
    // The shot's classic particles from the last camera command, so they keep falling
    // through the game's own camera while its replay UI (F9) owns the view.
    struct Particles {
        bool enabled = false, despawn = false;
        float height = 0, intensity = 1;
        int preset = 0;
    };
    static Particles last_particles{};
    bool keep_particles = false; // this view drew them through the game's camera
    auto command = std::atomic_load_explicit(&gCommand, std::memory_order_acquire);
    if (!command)
        lens_pinned = false;
    // A Stage camera command names "stage:<map>" instead of a .dem. Before the
    // first command, or while only a Release command sits in gCommand (such as
    // after an in-place Replay -> Stage transition), the editor's Stage bit
    // decides how readiness is judged.
    const bool active_command = command && command->wire.mode != std::uint32_t(Mode::Release);
    const bool stage_command = active_command && stage::is_name(command->wire.demo_name);
    const bool stage_session = active_command ? stage_command : editor_stage_mode();
    Status status{};
    status.frame_count = ++frames;
    status.hook_calls = gHookCalls.load();
    double now = now_seconds();
    // The Stage weather clock runs from the session's first view at the Stage
    // timescale; leaving the Stage (or another Stage map) starts it again. A
    // playing shot follows its own phase (weather_time), and the sandbox wall
    // clock (single clips, Anim Play, cloth) runs at the same timescale.
    double stage_speed = stage_session ? editor_stage_playback_speed() : 1.0;
    // A playing speed-curve shot drives the Stage timescale (clips, cloth and
    // the sandbox wall clock) with the curve's speed at its phase.
    if (stage_command && command->shot && command->shot->has_speed &&
        command->wire.mode == std::uint32_t(Mode::Play) && command->wire.command == seen &&
        !completed)
        stage_speed = command->shot->speed.speed_at(phase);
    scene_sandbox_runtime::set_stage_timescale(stage_speed);
    if (stage_session)
        gStageWeatherWall = gStageWeatherClock.wall(
            now, stage_command ? stage::session_key(command->wire.demo_name) : 0, stage_speed);
    else {
        gStageWeatherClock.reset();
        gStageWeatherWall = 0;
    }
    status.frame_interval_ms = last_real ? 1000 * (now - last_real) : 0;
    largest_interval = std::max(largest_interval, status.frame_interval_ms);
    status.max_frame_interval_ms = largest_interval;
    double real_delta = last_real ? std::max(0.0, now - last_real) : 0;
    last_real = now;
    tick_sandbox.wall_dt = real_delta;
    float original_xyz[3]{}, original_angles[3]{}, original_fov = 0, original_aspect = 0;
    unsigned char flags = 0;
    int width = 0, height = 0;
    bool view_ok = read_memory(view + 0x4a0, original_xyz, sizeof(original_xyz)) &&
                   read_memory(view + 0x4b8, original_angles, sizeof(original_angles)) &&
                   read_value(view + 0x498, original_fov) &&
                   read_value(view + gCameraCache.view_layout.aspect, original_aspect) &&
                   read_value(view + gCameraCache.view_layout.flags, flags) &&
                   read_value(view + 0x430, width) && read_value(view + 0x438, height);
    CameraPose original{};
    for (int i = 0; i < 3; ++i) {
        original[i] = original_xyz[i];
        original[i + 3] = original_angles[i];
    }
    original[6] = original_aspect;
    for (int i = 0; i < 7; ++i) {
        status.original_pose[i] = original[i];
        status.applied_pose[i] = original[i];
    }
    status.original_fov = status.applied_fov = original_fov;
    // Diagnostics keep the rendered value; the camera code below uses a
    // usable one, so a game cinematic's extreme zoom does not end the session.
    static float usable_game_fov = 90.0f;
    original_fov = steady_game_fov(original_fov, usable_game_fov);
    DemoState demo{};
    bool demo_ok = read_demo(demo);
    editor_set_engine_paused(demo_ok && demo.playing && !stage_session && !demo.seeking,
                             demo.engine_paused);
    // Published for the worker's seek relief: the setup hook is the only place
    // that reads the game's demo state safely, once per main view.
    gDemoSeeking.store(demo.seeking, std::memory_order_relaxed);
    // Keep Panorama UI animation clocks synchronized with host_framerate during
    // fixed-step export (POV HUD flashes stay at real video cadence).
    {
        const std::uint32_t stage_step = editor_stage_fixed_step_fps();
        const bool fixed_step_active = video::wants_fixed_step() || stage_step > 0;
        double host_rate = 0.0;
        if (fixed_step_active)
            gHostFramerateStep.read(host_rate);
        panorama_clock::set_fixed_step_hint(stage_step > 0, host_rate, stage_step);
    }
    // Replay Ally-green / Enemy-red HUD team-color override relative to observed hero.
    update_replay_ally_enemy_colors(stage_session, demo_ok, demo);
    // D1-5: Guarded <60 fps live replay preview helper for ragdoll simulation.
    {
        const bool live_replay_preview =
            !stage_session && demo_ok && demo.playing && !demo.paused && !demo.seeking;
        const bool recording_now =
            editor_recording_locks_cameras(editor_recording_status().state) ||
            player_capture::is_capture_active() || video::fixed_step_fps() > 0 ||
            editor_stage_fixed_step_fps() > 0;
        double effective_speed = editor_snapshot().playback_speed;
        if (active_command && command->wire.mode == std::uint32_t(Mode::Play)) {
            effective_speed = (std::max)(effective_speed, double(command->wire.speed));
            if (command->shot && command->shot->has_speed)
                effective_speed =
                    (std::max)(effective_speed, command->shot->speed.speed_at(phase));
        }
        gLowFpsRagdollGuard.update(live_replay_preview, recording_now, demo_ok && demo.seeking,
                                   effective_speed, status.frame_interval_ms);
    }
    // Track un-zoomed baseline game FOV so Attach ADS (D1-4) detects hero aiming cleanly.
    const double raw_game_fov = status.original_fov;
    static double ads_baseline_fov = 90.0;
    if (std::isfinite(raw_game_fov) && raw_game_fov >= 75.0 && raw_game_fov <= 125.0) {
        if (raw_game_fov > ads_baseline_fov)
            ads_baseline_fov = raw_game_fov;
        else
            ads_baseline_fov += (raw_game_fov - ads_baseline_fov) * 0.02;
    }
    const bool hero_zoomed_now = !stage_session && std::isfinite(raw_game_fov) &&
                                 raw_game_fov > 5.0 && raw_game_fov < ads_baseline_fov - 4.0;
    status.tick = demo.tick;
    if (demo_ok)
        sound_capture_clock(demo.tick, demo.time);
    sample_replay_lift_view(demo, demo_ok, stage_command, original_xyz, original_angles,
                            original_fov);
    status.paused = demo.paused;
    tick_sandbox.paused_replay =
        !stage_session && demo_ok && demo.playing && demo.paused && !demo.seeking;
    status.engine_time = demo.time;
    std::snprintf(status.demo_name, sizeof(status.demo_name), "%s", demo.name);
    // Echo the Stage identity while it holds, so the controller's session check
    // compares the same text it sent.
    if (stage_command && stage::session_admitted(demo_ok, demo.playing))
        std::snprintf(status.demo_name, sizeof(status.demo_name), "%s",
                      command->wire.demo_name);
    status.ack_command = seen;
    status.phase = phase;
    // Camera-preview PiP: whether this view rendered the preview camera. Any
    // other view ends a capture burst's exposure hold.
    bool pip_view_now = false;
    auto finish = [&](State state, unsigned error, const char* message) {
        // An aborted burst always ends the hold (taken on every view so a
        // stale abort never cuts a later burst's hold short).
        const bool pip_aborted = camera_pip::take_abort();
        if (!pip_view_now || pip_aborted)
            gPipExposureLock.restore();
        if (state == State::Fault || state == State::Stopped || state == State::Unsupported) {
            lens_pinned = false;
            if (!keep_particles)
                confetti::disable();
        }
        // A successful restore clears the effect owner's error, but a fault that
        // stopped the shot must still report why the cvars were refused on both
        // the faulting frame and follow-up views while the command stays faulted.
        const unsigned effect_error_before_restore = gEffects.error;
        // Keep the first specific fault message and effect error: the per-frame
        // fallback on the next view would otherwise replace them before the
        // editor reads them.
        if (state == State::Fault && error) {
            if (first_fault_code != error) {
                first_fault_code = error;
                first_fault_effect_error = effect_error_before_restore;
                std::snprintf(first_fault_message, sizeof(first_fault_message), "%s", message);
            } else if (first_fault_message[0]) {
                message = first_fault_message;
            }
        }
        // The attach branches set the hidden handle every frame; only a
        // terminal state may clear it, or per-frame status calls would wipe it
        // before the render thread's draws.
        // A completed path holds the final attached camera, so hiding stays
        // until the shot is stopped, faulted or released.
        if (state == State::Fault || state == State::Stopped || state == State::Unsupported)
            player_capture::set_hidden_handle(0, 100 + unsigned(state));
        // Stage: keep the local hero hidden while an active, non-faulted stage
        // lease holds the camera, or while a recording/capture pass is armed
        // (a take's pre-roll may briefly stop the lease before re-arming it).
        // Otherwise clear it at once on Fault, Stopped, Unsupported, Probe,
        // Release or heartbeat expiry so the playable hero reappears.
        {
            std::uint32_t wanted = 0;
            const bool faulted = error || state == State::Fault || state == State::Unsupported;
            const bool admitted = stage::session_admitted(demo_ok, demo.playing);
            const bool lease_active =
                stage_command &&
                (state == State::Armed || state == State::Playing ||
                 state == State::Completed) &&
                command && command->wire.mode != std::uint32_t(Mode::Release);
            bool capture_active = false;
            if (editor_stage_mode() && !faulted && admitted && !lease_active) {
                const auto recorder = video::current_state();
                capture_active = player_capture::is_capture_active() ||
                                 recorder == video::State::starting ||
                                 recorder == video::State::recording;
            }
            if (stage::hides_local_hero(stage_session, faulted, admitted, lease_active,
                                        capture_active))
                wanted = stage_local_pawn_handle();
            if (wanted != player_capture::stage_hidden_handle())
                player_capture::set_stage_hidden_handle(wanted);
        }
        char effect_restore_message[192]{};
        if ((state == State::Fault || state == State::Stopped) && !gEffects.restore()) {
            state = State::Fault;
            error = 36;
            if (gEffects.detail[0]) {
                std::snprintf(effect_restore_message, sizeof(effect_restore_message),
                              "Native effect restoration failed: %s", gEffects.detail);
                message = effect_restore_message;
            } else {
                message = "Native effect restoration failed; retry Stop / restore.";
            }
        }
        status.effect_count = gEffects.count;
        gGameplayCameraActive.store(
            !error && command && !(command->wire.flags & kGamePov) &&
            (state == State::Armed || state == State::Playing || state == State::Completed));
        const unsigned reported_effect_error =
            effect_error_before_restore ? effect_error_before_restore : first_fault_effect_error;
        status.effect_error = gEffects.error
                                  ? gEffects.error
                                  : (state == State::Fault ? reported_effect_error : 0);
        status.effect_frames = gEffects.frames;
        status.effect_phase = gEffects.phase;
        // Stage: a live map with no replay is ready; Replay keeps its exact rule.
        const bool session_ready = stage_session
                                       ? stage::session_admitted(demo_ok, demo.playing)
                                       : demo_ok && demo.playing && !demo.seeking;
        bool editor_ready = session_ready && view_ok &&
                            pose_valid(original) && std::isfinite(original_fov) &&
                            original_fov > 1 && original_fov < 179 && width > 0 && height > 0 &&
                            !(flags & 2) && state != State::Fault && state != State::Unsupported;
        CameraPose shown{};
        for (int i = 0; i < 7; ++i)
            shown[i] = status.applied_pose[i];
        if (editor_ready) {
            displayed_pose = shown;
            displayed_valid = true;
        }
        // A Stage world never pauses; it is editable while no shot plays.
        const bool editable =
            stage_session ? !(command && command->wire.mode == std::uint32_t(Mode::Play) &&
                              state == State::Playing)
                          : demo.paused;
        editor_update_view(editor_ready, editable,
                           editor_ready && state == State::Armed && command && command->manual,
                           shown, phase, demo.tick, status.applied_fov,
                           width > 0 ? std::uint32_t(width) : 0,
                           height > 0 ? std::uint32_t(height) : 0);
        status.state = std::uint32_t(state);
        status.error = error;
        status.phase = phase;
        const char* reported = message;
        if (!error && command && (command->wire.flags & kConfetti) && state != State::Stopped &&
            state != State::Probe)
            reported = confetti::status();
        std::snprintf(status.message, sizeof(status.message), "%s", reported);
        write_status(status);
        if (!pip_view_now) {
            const bool stage_live = stage_session && stage::session_admitted(demo_ok, demo.playing);
            publish_local_pawn_pose(stage_live);
            sample_live_take_view(stage_live);
        }
        // Without a Dolly camera (the game's own replay view, F9, or a camera still
        // starting), weather and lens rain follow the replay through the game's camera,
        // so they keep moving instead of holding the last published time.
        // A camera-preview PiP view keeps the clocks the main view published.
        if (pip_view_now) {
        } else if (!gWeatherClockPublished && demo_ok && demo.playing && view_ok) {
            const float effective_fov =
                (std::isfinite(status.applied_fov) && status.applied_fov > 1.0 &&
                 status.applied_fov < 179.0)
                    ? float(status.applied_fov)
                    : original_fov;
            const confetti::Camera game{{original_xyz[0], original_xyz[1], original_xyz[2]},
                                        {original_angles[0], original_angles[1],
                                         original_angles[2]},
                                        effective_fov};
            publish_weather_clock(demo, game);
        } else if (!gWeatherClockPublished && stage_session) {
            // Stage Release / Fault / empty command: drop shot and replay clock
            // immediately instead of letting the 3-tick freshness window linger.
            scene_sandbox_runtime::set_shot_clock(-1.0);
            scene_sandbox_runtime::set_session_clock(0.0, false);
            // Walking the hero (no Dolly camera yet): weather and lens rain
            // still run on the Stage wall clock through the game's camera.
            if (view_ok) {
                const confetti::Camera game{{original_xyz[0], original_xyz[1], original_xyz[2]},
                                            {original_angles[0], original_angles[1],
                                             original_angles[2]},
                                            original_fov};
                publish_weather_clock(demo, game, -1.0, true);
            }
        }
    };
    // C2-1/C2-2: Thin-lens optical aperture origin shift + conservative FOV overscan.
    // Shared across Manual (paused Replay/Stage), Play/Hold, and Release spectator views
    // without mutating authored manual_pose.
    const auto apply_optical_camera_offset = [](float xyz[3], const float angles[3],
                                                double& fov_live, double aspect_live) noexcept -> bool {
        const auto opt_cfg = optical_sampler::current_config();
        if (!opt_cfg.active())
            return false;
        const float asp = aspect_live > 0.1 ? float(aspect_live) : (16.0f / 9.0f);
        optical_sampler::set_runtime_sample(opt_cfg.sample_index, float(fov_live), asp);
        const auto opt = optical_sampler::active_frame_params();
        bool modified = false;
        if (std::abs(opt.origin_right_shift) > 1e-6f ||
            std::abs(opt.origin_up_shift) > 1e-6f) {
            constexpr float kRad = 0.017453292519943295f;
            const float sp = std::sin(angles[0] * kRad), cp = std::cos(angles[0] * kRad);
            const float sy = std::sin(angles[1] * kRad), cy = std::cos(angles[1] * kRad);
            const float sr = std::sin(angles[2] * kRad), cr = std::cos(angles[2] * kRad);
            const float right[3] = {-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy,
                                    -sr * cp};
            const float up[3] = {cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
            for (int i = 0; i < 3; ++i)
                xyz[i] += right[i] * opt.origin_right_shift + up[i] * opt.origin_up_shift;
            modified = true;
        }
        if (opt.fov_overscan > 1.0001f) {
            fov_live = std::clamp(fov_live * double(opt.fov_overscan), 5.0, 170.0);
            modified = true;
        }
        return modified;
    };
    // In Game Follow mode (stock hero rig / PlayerView), the game owns pose
    // and movement offsets; apply an optional FOV override cleanly on view + 0x498
    // before projection matrices are built, and optionally run Follow-only
    // Projectile Follow (C3-4) when armed in DLYKFD01.
    const auto apply_follow_fov_override = [&]() noexcept -> float {
        float effective_fov = original_fov;
        if (!stage_session && view_ok && !(flags & 2) && width > 0 && height > 0 &&
            demo_ok && demo.playing && !demo.seeking) {
            const double ov = editor_follow_fov_override();
            if (std::isfinite(ov) && ov > 1.0 && ov < 179.0) {
                const float value = float(ov);
                std::memcpy(reinterpret_cast<void*>(view + 0x498), &value, 4);
                status.applied_fov = ov;
                effective_fov = value;
            }
        }
        return effective_fov;
    };
    const auto apply_follow_projectile_override =
        [&](float (&view_xyz)[3], float (&view_angles)[3], float view_fov) noexcept -> bool {
        static proj_follow_runtime::ProjectileFollowV2State prj_v2;
        static attach_runtime::SceneEntity tracked_ent{};
        static bool have_tracked_ent = false;
        static int rescan_cooldown = 0;
        static std::array<attach_runtime::SceneEntity, 64> proj_scratch{};
        std::size_t proj_scratch_count = 0;
        static std::array<confetti::ActiveEffect, 256> active_eff_scratch{};
        static std::array<std::uintptr_t, 256> baseline_eff{};
        static std::size_t baseline_eff_count = 0;
        static bool baseline_primed = false;
        static double prev_demo_time = -1.0;
        static int prev_demo_tick = -1;
        static std::uint32_t prev_cmd_id = 0;
        static bool prev_play_active = false;
        static std::array<proj_follow_runtime::RecentProjectileInfo,
                          proj_follow_runtime::LiveTelemetry::kMaxRecent>
            recent_list{};
        static std::uint32_t recent_count = 0;

        const auto ed = editor_snapshot();
        const auto kf = editor_killfeed_config();
        auto prj_cfg = editor_proj_follow_v2_config();
        if (prj_cfg.sequence == 0)
            prj_cfg.blend_out_s = kf.proj_return_s;
        const bool base_ok = !stage_session && view_ok && !(flags & 2) && width > 0 && height > 0 &&
                             demo_ok && !demo.seeking && ed.follow_active &&
                             kf.projectile_follow() && gCameraCache.basis != nullptr &&
                             gClient != 0;
        const auto clear_all_state = [&](bool clear_recent) noexcept {
            prj_v2.reset();
            have_tracked_ent = false;
            rescan_cooldown = 0;
            baseline_eff_count = 0;
            baseline_primed = false;
            prev_demo_time = -1.0;
            prev_demo_tick = -1;
            if (clear_recent)
                recent_count = 0;
        };
        if (!base_ok) {
            clear_all_state(!ed.follow_active || !kf.projectile_follow());
            prev_cmd_id = 0;
            prev_play_active = false;
            proj_follow_runtime::LiveTelemetry tel{};
            tel.active = false;
            tel.recent_count = recent_count;
            for (std::uint32_t i = 0; i < recent_count; ++i) {
                tel.recent[i] = recent_list[i];
                tel.recent[i].active_now = false;
            }
            editor_publish_proj_follow_telemetry(tel);
            return false;
        }

        // Deterministic reset on rewind, jump, or new POV take command so preview and
        // fixed-step export produce identical projectile blend curves.
        const std::uint32_t cur_cmd_id = command ? command->wire.command : 0u;
        const bool cur_play_active =
            command && command->wire.mode == std::uint32_t(Mode::Play) &&
            (command->wire.flags & kGamePov) != 0u;
        const bool timeline_jumped =
            (prev_demo_tick >= 0 && demo.tick < prev_demo_tick) ||
            (prev_demo_time >= 0.0 &&
             (demo.time < prev_demo_time - 0.05 || demo.time > prev_demo_time + 1.5)) ||
            (cur_play_active && (!prev_play_active || cur_cmd_id != prev_cmd_id));
        if (timeline_jumped)
            clear_all_state(false);
        prev_cmd_id = cur_cmd_id;
        prev_play_active = cur_play_active;

        // Compute deterministic replay-time dt (immune to fixed-step wall-clock slowdowns).
        // Distinguish the initial primed frame (prev_demo_time < 0) from stalled/duplicate
        // frames (demo.idle_record or demo.time <= prev_demo_time) so we never fabricate
        // a phantom demo.interval step or decay velocity toward zero on paused/duplicate views.
        const std::uint32_t fixed_fps = video::fixed_step_fps();
        const bool clock_stalled =
            demo.idle_record || (prev_demo_time >= 0.0 && demo.time <= prev_demo_time);
        const bool step_paused = !demo.playing || demo.paused || clock_stalled;
        double game_dt = 0.0;
        if (!step_paused) {
            if (prev_demo_time >= 0.0 && demo.time > prev_demo_time) {
                game_dt = demo.time - prev_demo_time;
            } else if (fixed_fps > 0 && cur_play_active && command) {
                game_dt = double(command->wire.speed) / double(fixed_fps);
            } else if (demo.interval > 1e-6) {
                game_dt = demo.interval;
            } else {
                game_dt = real_delta;
            }
        }
        prev_demo_time = demo.time;
        prev_demo_tick = demo.tick;
        const float dt =
            float(std::clamp(game_dt > 0.0 ? game_dt : (1.0 / 60.0), 1.0 / 2400.0, 0.1));

        proj_follow_runtime::CameraFrame hero_cam{};
        for (int i = 0; i < 3; ++i) {
            hero_cam.pos[i] = view_xyz[i];
            hero_cam.angles[i] = view_angles[i];
        }
        hero_cam.fov = view_fov;

        // Locate the followed hero's live origin, pawn handle, and controller handle from gHeroNodes.
        float hero_origin[3]{view_xyz[0], view_xyz[1], view_xyz[2]};
        std::uintptr_t followed_pawn = 0;
        std::uint32_t followed_handle = 0;
        std::uint32_t followed_controller = 0;
        if (const auto nodes = std::atomic_load(&gHeroNodes)) {
            float best_d2 = 450.0f * 450.0f;
            for (std::uint32_t hi = 0; hi < nodes->count; ++hi) {
                const auto& h = nodes->heroes[hi];
                float hpos[3]{};
                if (!h.node || !read_memory(h.node + nodes->origin, hpos, sizeof(hpos)) ||
                    !std::isfinite(hpos[0]) || !std::isfinite(hpos[1]) || !std::isfinite(hpos[2]))
                    continue;
                const float dx = hpos[0] - view_xyz[0];
                const float dy = hpos[1] - view_xyz[1];
                const float dz = hpos[2] - view_xyz[2];
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < best_d2) {
                    best_d2 = d2;
                    for (int a = 0; a < 3; ++a)
                        hero_origin[a] = hpos[a];
                    followed_pawn = h.pawn;
                    followed_handle = h.handle;
                }
            }
        }
        if (followed_pawn && prj_cfg.pawn_controller_offset >= 8u &&
            prj_cfg.pawn_controller_offset <= 0x8000u) {
            std::uint32_t ctrl_h = 0;
            if (read_value(followed_pawn + prj_cfg.pawn_controller_offset, ctrl_h) &&
                ctrl_h != 0xffffffffu)
                followed_controller = ctrl_h;
        }
        const auto handle_matches_followed = [&](std::uint32_t oh) noexcept -> bool {
            if (oh == 0u || oh == 0xffffffffu)
                return false;
            if (followed_handle &&
                (oh == followed_handle || (oh & 0x7fffu) == (followed_handle & 0x7fffu)))
                return true;
            if (followed_controller &&
                (oh == followed_controller || (oh & 0x7fffu) == (followed_controller & 0x7fffu)))
                return true;
            return false;
        };

        if (!step_paused)
            prj_v2.observe_ability_cooldowns(nullptr, double(dt));

        EditorAttachConfig attach_cfg{};
        const bool have_attach = editor_attach_config(attach_cfg);
        const auto offsets = have_attach ? attach_runtime::offsets_from(attach_cfg)
                                         : attach_runtime::Offsets{};

        bool active_entity_alive = false;
        float active_origin[3]{};
        float active_angles[3]{};
        proj_follow_runtime::ParticleCpSample particle_sample{};

        // Helper to read CP0 of an active particle effect using verified offsets.
        auto read_effect_cp0 = [&](std::uintptr_t coll, std::uintptr_t pbase,
                                   std::uintptr_t psize, float out_cp0[3],
                                   std::uintptr_t& out_cp0_ent,
                                   char norm_path[live_take::kVfxPathCap]) noexcept -> bool {
            std::uintptr_t coll_vt = 0;
            if (!read_value(coll, coll_vt) ||
                !resolve_live_particle_offsets(coll_vt, pbase, psize))
                return false;
            const auto& po = gLiveParticleOffsets;
            std::int32_t cp_count = 0;
            std::uintptr_t cp_map = 0, cp_array = 0;
            if (!read_value(coll + po.cp_count_off, cp_count) || cp_count < 1 || cp_count > 128 ||
                !read_value(coll + po.cp_map_off, cp_map) || cp_map < 0x10000 ||
                !read_value(coll + po.cp_array_off, cp_array) || cp_array < 0x10000)
                return false;
            std::uint8_t slot0 = 0xffu;
            if (!read_value(cp_map, slot0) || slot0 == 0xffu ||
                static_cast<std::int32_t>(slot0) >= cp_count)
                return false;
            const std::uintptr_t cp0_addr = cp_array + std::uintptr_t(slot0) * po.cp_stride;
            if (!read_memory(cp0_addr, out_cp0, sizeof(float) * 3) ||
                !std::isfinite(out_cp0[0]) || !std::isfinite(out_cp0[1]) ||
                !std::isfinite(out_cp0[2]) || std::abs(out_cp0[0]) > 1e6f ||
                std::abs(out_cp0[1]) > 1e6f || std::abs(out_cp0[2]) > 1e6f)
                return false;
            out_cp0_ent = 0;
            if (po.cp_entity_off)
                read_value(cp0_addr + po.cp_entity_off, out_cp0_ent);
            if (norm_path) {
                norm_path[0] = '\0';
                std::uintptr_t def_handle = 0, name_slot = 0, name_ptr = 0;
                char raw_path[256]{};
                if (read_value(coll + po.def_off, def_handle) && def_handle >= 0x10000 &&
                    read_value(def_handle + 0x08, name_slot) && name_slot >= 0x10000) {
                    if (!(read_value(name_slot, name_ptr) && name_ptr >= 0x10000 &&
                          read_cstr_seh(reinterpret_cast<const char*>(name_ptr), raw_path,
                                        sizeof(raw_path)) &&
                          live_take::normalize_vpcf_path(raw_path, norm_path,
                                                         live_take::kVfxPathCap))) {
                        if (read_cstr_seh(reinterpret_cast<const char*>(name_slot), raw_path,
                                          sizeof(raw_path))) {
                            live_take::normalize_vpcf_path(raw_path, norm_path,
                                                           live_take::kVfxPathCap);
                        }
                    }
                }
            }
            return true;
        };

        auto record_recent_proj = [&](std::uint32_t ent_idx, const char* name, int slot,
                                      float dist_hu, bool owned) noexcept {
            if (!ent_idx || !name || !name[0])
                return;
            for (std::uint32_t i = 0; i < recent_count; ++i) {
                if (recent_list[i].entity_index == ent_idx) {
                    recent_list[i].last_seen_tick = demo.tick;
                    recent_list[i].distance_hu = dist_hu;
                    recent_list[i].owned_by_hero = owned;
                    recent_list[i].active_now = true;
                    if (slot > 0)
                        recent_list[i].ability_slot = slot;
                    return;
                }
            }
            constexpr std::uint32_t kMax =
                std::uint32_t(proj_follow_runtime::LiveTelemetry::kMaxRecent);
            if (recent_count < kMax) {
                for (std::uint32_t i = recent_count; i > 0; --i)
                    recent_list[i] = recent_list[i - 1];
                ++recent_count;
            } else {
                for (std::uint32_t i = kMax - 1; i > 0; --i)
                    recent_list[i] = recent_list[i - 1];
            }
            auto& dst = recent_list[0];
            dst = proj_follow_runtime::RecentProjectileInfo{};
            dst.entity_index = ent_idx;
            dst.ability_slot = slot;
            dst.last_seen_tick = demo.tick;
            dst.distance_hu = dist_hu;
            dst.owned_by_hero = owned;
            dst.active_now = true;
            std::strncpy(dst.name, name, sizeof(dst.name) - 1);
            dst.name[sizeof(dst.name) - 1] = '\0';
        };

        // 1. Sample currently tracked entity or particle effect if active.
        if (demo.playing && !demo.paused &&
            (prj_v2.phase == proj_follow_runtime::FollowPhase::BlendIn ||
             prj_v2.phase == proj_follow_runtime::FollowPhase::Following)) {
            if (prj_v2.source == proj_follow_runtime::TrackSource::EntityProjectile &&
                have_tracked_ent && have_attach) {
                active_entity_alive = attach_runtime::sample_projectile_entity(
                    offsets, tracked_ent, active_origin, active_angles);
            } else if (prj_v2.source == proj_follow_runtime::TrackSource::ParticleCpFallback &&
                       prj_cfg.particle_fallback && prj_v2.tracked_effect_id != 0) {
                std::uintptr_t pbase = 0, psize = 0;
                const std::size_t n_eff = confetti::api_snapshot_active_effects(
                    active_eff_scratch.data(), active_eff_scratch.size(), &pbase, &psize);
                for (std::size_t ei = 0; ei < n_eff; ++ei) {
                    if (active_eff_scratch[ei].effect != prj_v2.tracked_effect_id)
                        continue;
                    float cp0[3]{};
                    std::uintptr_t cp0_ent = 0;
                    if (read_effect_cp0(active_eff_scratch[ei].collection, pbase, psize, cp0,
                                        cp0_ent, nullptr)) {
                        particle_sample.valid = true;
                        particle_sample.effect_id = prj_v2.tracked_effect_id;
                        particle_sample.ability_slot = prj_v2.tracked_slot;
                        particle_sample.owned_by_hero = true;
                        for (int a = 0; a < 3; ++a)
                            particle_sample.origin[a] = cp0[a];
                    }
                    break;
                }
            }
        }

        // 2. When Idle, scan for new projectiles and particle-CP candidates.
        // In fixed-step export (or explicit target lock), scan on every game tick so
        // fast casts are never missed between render-frame cooldowns.
        proj_follow_runtime::ProjectileCandidate cands[64]{};
        std::size_t cand_count = 0;
        const bool scan_now =
            demo.playing && !demo.paused && prj_v2.phase == proj_follow_runtime::FollowPhase::Idle &&
            (fixed_fps > 0 || kf.proj_target != 0u || rescan_cooldown <= 0);
        if (scan_now) {
            rescan_cooldown = (fixed_fps > 0) ? 0 : 2;
            for (std::uint32_t i = 0; i < recent_count; ++i)
                recent_list[i].active_now = false;
            if (have_attach) {
                std::uintptr_t entity_system = 0;
                if (attach_runtime::locate_entity_system(reinterpret_cast<HMODULE>(gClient),
                                                         entity_system) &&
                    attach_runtime::walk_projectile_entities(
                        entity_system, offsets, proj_scratch.data(), proj_scratch.size(),
                        proj_scratch_count, prj_cfg.owner_entity_offset)) {
                    const bool owner_schema_ready = prj_cfg.owner_entity_offset >= 8u &&
                                                    prj_cfg.owner_entity_offset <= 0x8000u &&
                                                    (followed_handle != 0u || followed_controller != 0u);
                    for (std::size_t pi = 0; pi < proj_scratch_count; ++pi) {
                        const auto& p = proj_scratch[pi];
                        if (cand_count >= 64)
                            break;
                        auto& dst = cands[cand_count++];
                        dst.entity_index = p.entity_index;
                        dst.handle = p.handle;
                        dst.ability_slot = infer_ability_slot_from_name(p.designer_name);
                        if (dst.ability_slot == 0 && p.model_path[0])
                            dst.ability_slot = infer_ability_slot_from_name(p.model_path);
                        dst.owner_known = owner_schema_ready && (p.owner_handle != 0u &&
                                                                 p.owner_handle != 0xffffffffu);
                        dst.owned_by_hero = dst.owner_known && handle_matches_followed(p.owner_handle);
                        if (dst.ability_slot > 0 && (!dst.owner_known || dst.owned_by_hero))
                            prj_v2.notify_ability_cast(dst.ability_slot);
                        const char* disp = p.designer_name[0] ? p.designer_name : "projectile";
                        std::strncpy(dst.name, disp, sizeof(dst.name) - 1);
                        dst.name[sizeof(dst.name) - 1] = '\0';
                        for (int a = 0; a < 3; ++a) {
                            dst.origin[a] = p.origin[a];
                            dst.angles[a] = p.angles[a];
                        }
                        dst.has_velocity = false;
                        const float dx = p.origin[0] - hero_origin[0];
                        const float dy = p.origin[1] - hero_origin[1];
                        const float dz = p.origin[2] - hero_origin[2];
                        const float d = std::hypot(std::hypot(dx, dy), dz);
                        if (d <= 2200.0f || dst.owned_by_hero)
                            record_recent_proj(p.entity_index, disp, dst.ability_slot, d,
                                               dst.owned_by_hero);
                    }
                }
            }
            if (prj_cfg.particle_fallback && cand_count == 0) {
                std::uintptr_t pbase = 0, psize = 0;
                const std::size_t n_eff = confetti::api_snapshot_active_effects(
                    active_eff_scratch.data(), active_eff_scratch.size(), &pbase, &psize);
                if (!baseline_primed) {
                    baseline_eff_count = (std::min)(n_eff, baseline_eff.size());
                    for (std::size_t i = 0; i < baseline_eff_count; ++i)
                        baseline_eff[i] = active_eff_scratch[i].effect;
                    std::sort(baseline_eff.begin(),
                              baseline_eff.begin() + std::ptrdiff_t(baseline_eff_count));
                    baseline_primed = true;
                } else {
                    float best_p_d2 = 380.0f * 380.0f;
                    for (std::size_t ei = 0; ei < n_eff; ++ei) {
                        const std::uintptr_t eff = active_eff_scratch[ei].effect;
                        const std::uintptr_t coll = active_eff_scratch[ei].collection;
                        if (eff < 0x10000 || coll < 0x10000)
                            continue;
                        if (std::binary_search(
                                baseline_eff.begin(),
                                baseline_eff.begin() + std::ptrdiff_t(baseline_eff_count), eff))
                            continue;
                        float cp0[3]{};
                        std::uintptr_t cp0_ent = 0;
                        char norm_path[live_take::kVfxPathCap]{};
                        if (!read_effect_cp0(coll, pbase, psize, cp0, cp0_ent, norm_path))
                            continue;
                        bool owned = false;
                        if (followed_pawn || followed_handle || followed_controller) {
                            if (cp0_ent &&
                                (cp0_ent == followed_pawn ||
                                 ((cp0_ent >> 32) == 0 &&
                                  handle_matches_followed(static_cast<std::uint32_t>(cp0_ent))))) {
                                owned = true;
                            } else {
                                std::uintptr_t eff_owner = 0;
                                if (read_value(eff + 0x50, eff_owner) && eff_owner != 0 &&
                                    (eff_owner == followed_pawn ||
                                     ((eff_owner >> 32) == 0 &&
                                      handle_matches_followed(
                                          static_cast<std::uint32_t>(eff_owner))))) {
                                    owned = true;
                                }
                            }
                        }
                        const float dx = cp0[0] - hero_origin[0];
                        const float dy = cp0[1] - hero_origin[1];
                        const float dz = cp0[2] - (hero_origin[2] + 48.0f);
                        const float d2 = dx * dx + dy * dy + dz * dz;
                        if (!owned && d2 > best_p_d2)
                            continue;
                        if (!norm_path[0] ||
                            attach_runtime::str_contains_ci(norm_path, "ambient") ||
                            attach_runtime::str_contains_ci(norm_path, "footstep") ||
                            attach_runtime::str_contains_ci(norm_path, "ui/"))
                            continue;
                        const bool is_ability_fx =
                            attach_runtime::str_contains_ci(norm_path, "abilities/") ||
                            attach_runtime::str_contains_ci(norm_path, "projectile") ||
                            attach_runtime::str_contains_ci(norm_path, "missile") ||
                            attach_runtime::str_contains_ci(norm_path, "orb");
                        if (!is_ability_fx)
                            continue;
                        const int slot = infer_ability_slot_from_name(norm_path);
                        if (slot > 0 && owned)
                            prj_v2.notify_ability_cast(slot);
                        if (d2 < best_p_d2) {
                            best_p_d2 = d2;
                            particle_sample.valid = true;
                            particle_sample.effect_id = std::uint64_t(eff);
                            particle_sample.ability_slot = slot;
                            particle_sample.owned_by_hero = owned;
                            const char* slash = std::strrchr(norm_path, '/');
                            const char* short_name = (slash && slash[1]) ? (slash + 1) : norm_path;
                            std::strncpy(particle_sample.name, short_name,
                                         sizeof(particle_sample.name) - 1);
                            particle_sample.name[sizeof(particle_sample.name) - 1] = '\0';
                            for (int a = 0; a < 3; ++a)
                                particle_sample.origin[a] = cp0[a];
                            particle_sample.has_velocity = false;
                        }
                    }
                    if (!particle_sample.valid) {
                        baseline_eff_count = (std::min)(n_eff, baseline_eff.size());
                        for (std::size_t i = 0; i < baseline_eff_count; ++i)
                            baseline_eff[i] = active_eff_scratch[i].effect;
                        std::sort(baseline_eff.begin(),
                                  baseline_eff.begin() + std::ptrdiff_t(baseline_eff_count));
                    }
                }
            }
        } else if (demo.playing && !demo.paused && rescan_cooldown > 0) {
            --rescan_cooldown;
        }

        const auto out = prj_v2.step(prj_cfg, hero_cam, hero_origin, kf.proj_behind, kf.proj_height,
                                     kf.projectile_return_hero(), kf.proj_target, dt, step_paused,
                                     active_entity_alive, active_origin, active_angles, cands,
                                     cand_count, particle_sample);

        proj_follow_runtime::LiveTelemetry tel{};
        tel.active = true;
        tel.phase = out.phase;
        tel.source = out.source;
        tel.tracked_slot = out.tracked_slot;
        tel.tracked_entity_index = out.tracked_entity_index;
        tel.distance_hu = out.distance_hu;
        tel.blocked_by_slot = out.blocked_by_slot;
        tel.blocked_by_owner = out.blocked_by_owner;
        std::memcpy(tel.tracked_name, out.tracked_name, sizeof(tel.tracked_name));
        tel.recent_count = recent_count;
        for (std::uint32_t i = 0; i < recent_count; ++i)
            tel.recent[i] = recent_list[i];
        editor_publish_proj_follow_telemetry(tel);

        if (out.override_camera) {
            if (out.source == proj_follow_runtime::TrackSource::EntityProjectile &&
                (!have_tracked_ent || tracked_ent.entity_index != out.tracked_entity_index)) {
                have_tracked_ent = false;
                for (std::size_t pi = 0; pi < proj_scratch_count; ++pi) {
                    const auto& p = proj_scratch[pi];
                    if (p.entity_index == out.tracked_entity_index) {
                        tracked_ent = p;
                        have_tracked_ent = true;
                        break;
                    }
                }
            }
            for (int i = 0; i < 3; ++i) {
                view_xyz[i] = out.camera.pos[i];
                view_angles[i] = out.camera.angles[i];
                status.applied_pose[i] = out.camera.pos[i];
                status.applied_pose[i + 3] = out.camera.angles[i];
            }
            camera_view::apply(gCameraCache, view, view_xyz, view_angles);
            return true;
        }
        if (out.phase == proj_follow_runtime::FollowPhase::Idle)
            have_tracked_ent = false;
        return false;
    };
    const auto apply_spectate_pov_and_shake =
        [&](float (&view_xyz)[3], float (&view_angles)[3], float view_fov, double eval_t,
            bool proj_overrode) noexcept {
        bool modified = false;
        const auto pov_cfg = editor_pov_smooth_config();
        if (!proj_overrode && !stage_session && view_ok && !(flags & 2) && width > 0 &&
            height > 0 && demo_ok && !demo.seeking && gCameraCache.basis != nullptr &&
            pov_cfg.active()) {
            double replay_tick = double(demo.tick);
            if (demo.interval > 1e-6 && std::isfinite(demo.time) && demo.time >= 0.0) {
                const double frac_tick = demo.time / demo.interval;
                if (std::abs(frac_tick - replay_tick) <= 4.0)
                    replay_tick = frac_tick;
            }
            const double dt_s = demo.paused ? 0.0 : std::clamp(real_delta, 0.0, 0.25);
            const double raw_ang[3]{double(view_angles[0]), double(view_angles[1]),
                                    double(view_angles[2])};
            const auto smoothed =
                pov_smooth::evaluate(pov_cfg, raw_ang, replay_tick, dt_s, gPovCausalState);
            if (std::isfinite(smoothed.pitch) && std::isfinite(smoothed.yaw) &&
                std::isfinite(smoothed.roll)) {
                view_angles[0] = float(smoothed.pitch);
                view_angles[1] = float(smoothed.yaw);
                view_angles[2] = float(smoothed.roll);
                modified = true;
            }
        } else {
            gPovCausalState.reset();
        }
        const auto phys_cfg = editor_phys_shake_config();
        if (phys_cfg.physical_mode && phys_cfg.active() &&
            (phys_cfg.apply_mask & phys_shake_wire::kApplySpectating) != 0u && view_ok &&
            !(flags & 2) && width > 0 && height > 0 && gCameraCache.basis != nullptr) {
            double sxyz[3]{double(view_xyz[0]), double(view_xyz[1]), double(view_xyz[2])};
            double spyr[3]{double(view_angles[0]), double(view_angles[1]), double(view_angles[2])};
            if (gSpectatePhysShake.apply(phys_cfg, phys_shake_wire::kApplySpectating, eval_t,
                                         demo.paused ? 0.0 : real_delta, double(view_fov), sxyz,
                                         spyr)) {
                if (std::isfinite(sxyz[0]) && std::isfinite(sxyz[1]) && std::isfinite(sxyz[2]) &&
                    std::isfinite(spyr[0]) && std::isfinite(spyr[1]) && std::isfinite(spyr[2])) {
                    for (int i = 0; i < 3; ++i) {
                        view_xyz[i] = float(sxyz[i]);
                        view_angles[i] = float(std::remainder(spyr[i], 360.0));
                    }
                    modified = true;
                }
            }
        } else {
            gSpectatePhysShake.reset();
        }
        if (modified) {
            camera_view::apply(gCameraCache, view, view_xyz, view_angles);
            for (int i = 0; i < 3; ++i) {
                status.applied_pose[i] = view_xyz[i];
                status.applied_pose[i + 3] = view_angles[i];
            }
        }
    };
    // With the game's replay UI (F9) or Stage hero view in charge, the classic
    // particles follow its camera.
    const auto game_ui_particles = [&]() noexcept {
        if (editor_owner() != EditorOwner::GameUI || !last_particles.enabled || !view_ok ||
            (!stage_session && (!demo_ok || !demo.playing)))
            return false;
        const float effective_fov =
            (std::isfinite(status.applied_fov) && status.applied_fov > 1.0 &&
             status.applied_fov < 179.0)
                ? float(status.applied_fov)
                : original_fov;
        confetti::Camera game{{original_xyz[0], original_xyz[1], original_xyz[2]},
                              {original_angles[0], original_angles[1], original_angles[2]},
                              effective_fov};
        const WeatherFrameClock particle_clock = weather_frame_clock(demo, stage_session, -1.0);
        confetti::on_frame(particle_clock.time, particle_clock.playing, particle_clock.seeking,
                           &game, true, last_particles.height, last_particles.despawn,
                           last_particles.preset, last_particles.intensity);
        return true;
    };
    if (!command) {
        const float spec_fov = apply_follow_fov_override();
        float spec_xyz[3]{original_xyz[0], original_xyz[1], original_xyz[2]};
        float spec_ang[3]{original_angles[0], original_angles[1], original_angles[2]};
        const bool proj_on = apply_follow_projectile_override(spec_xyz, spec_ang, spec_fov);
        const double spec_t = (demo_ok && demo.playing) ? demo.time : now;
        apply_spectate_pov_and_shake(spec_xyz, spec_ang, spec_fov, spec_t, proj_on);
        keep_particles = game_ui_particles();
        if (!keep_particles)
            confetti::disable();
        player_capture::set_hidden_handle(0, 2);
        finish(State::Probe, 0, "Native view hook ready; load a local replay to test a camera.");
        return;
    }
    // Each view republishes its own state; only a successful path evaluation
    // below turns the native path clock back on.
    video::publish_path_replay_time(false, 0);
    player_capture::publish_replay_time(-1.0);
    // Configuration and shader discovery start on the verified startup worker,
    // before a camera command can arrive. Capture still requires its marker.
    player_capture::tick();
    const auto& c = command->wire;
    if (c.command != seen) {
        // Every new command is first acknowledged by a real matching main view.
        bool was_hold = previous_mode == std::uint32_t(Mode::Hold) ||
                        previous_mode == std::uint32_t(Mode::HoldCurrent);
        seen = c.command;
        status.ack_command = seen;
        fault = 0;
        first_fault_code = 0;
        first_fault_effect_error = 0;
        first_fault_message[0] = 0;
        if (c.mode == std::uint32_t(Mode::Manual)) {
            if (command->has_manual_pose)
                editor_set_anim_camera_lock(false);
            manual_pose = command->has_manual_pose ? command->manual_pose
                                                   : (displayed_valid ? displayed_pose : original);
            phase = gEffects.count ? gEffects.phase : 0;
            anchor = demo.time;
            started = false;
            completed = false;
            editor_reset_motion();
        } else if (c.mode == std::uint32_t(Mode::Hold)) {
            phase = c.start_phase;
            anchor = demo.time;
            started = false;
            completed = false;
        } else if (c.mode == std::uint32_t(Mode::Play)) {
            if (!was_hold) {
                phase = c.start_phase;
                anchor = demo.time;
            }
            play_base = phase;
            real_anchor = now;
            stage_clock.start(phase, now);
            started = false;
            completed = false;
            largest_interval = 0;
        } else if (c.mode == std::uint32_t(Mode::HoldCurrent)) {
            anchor = demo.time;
            started = false;
            completed = false;
        }
        previous_mode = c.mode;
        last_game = demo.time;
        last_tick = demo.tick;
        last_idle_record = demo.idle_record;
    }
    const bool confetti_enabled = (c.flags & kConfetti) != 0;
    const auto confetti_height = float((c.flags >> kConfettiHeightShift) & kConfettiHeightMask);
    const bool confetti_despawn = (c.flags & kConfettiDespawnOnGround) != 0;
    const int confetti_preset = int((c.flags >> kParticlePresetShift) & kParticlePresetMask);
    const auto confetti_intensity_raw =
        (c.flags >> kParticleIntensityShift) & kParticleIntensityMask;
    // Zero means "not sent"; older editors keep the original 1.0x intensity.
    const float confetti_intensity =
        confetti_intensity_raw ? float(confetti_intensity_raw) / 20.0f : 1.0f;
    if (c.mode != std::uint32_t(Mode::Release))
        last_particles = {confetti_enabled, confetti_despawn, confetti_height,
                          confetti_intensity, confetti_preset};
    if (c.mode == std::uint32_t(Mode::Release)) {
        const float rel_fov = apply_follow_fov_override();
        float rel_xyz[3]{original_xyz[0], original_xyz[1], original_xyz[2]};
        float rel_ang[3]{original_angles[0], original_angles[1], original_angles[2]};
        const bool proj_on = apply_follow_projectile_override(rel_xyz, rel_ang, rel_fov);
        const double rel_t = (demo_ok && demo.playing) ? demo.time : now;
        apply_spectate_pov_and_shake(rel_xyz, rel_ang, rel_fov, rel_t, proj_on);
        if (view_ok && gCameraCache.basis && !(flags & 2) &&
            optical_sampler::current_config().active()) {
            float opt_xyz[3] = {rel_xyz[0], rel_xyz[1], rel_xyz[2]};
            const float opt_ang[3] = {rel_ang[0], rel_ang[1], rel_ang[2]};
            double opt_fov = rel_fov > 1.0 ? double(rel_fov) : 90.0;
            const double opt_asp = original_aspect > 0.1 ? double(original_aspect) : (16.0 / 9.0);
            if (apply_optical_camera_offset(opt_xyz, opt_ang, opt_fov, opt_asp)) {
                camera_view::apply(gCameraCache, view, opt_xyz, opt_ang);
                if (std::abs(opt_fov - double(rel_fov)) > 1e-4) {
                    const float value = float(opt_fov);
                    std::memcpy(reinterpret_cast<void*>(view + 0x498), &value, 4);
                }
            }
        }
        keep_particles = game_ui_particles();
        finish(State::Stopped, 0, "Native camera released; the game owns the view.");
        return;
    }
    if (gWorkerError.load() || now - gHeartbeatTime.load() > 2.0) {
        fault = 10;
        finish(State::Fault, fault, "Dolly control connection expired; native camera released.");
        return;
    }
    if (fault) {
        finish(State::Fault, fault,
               "Native camera stopped; restart the shot after checking diagnostics.");
        return;
    }
    const char* unsupported_reason = nullptr;
    if (!gCameraCache.basis)
        unsupported_reason = "the camera basis helper was not resolved";
    else if (!view_ok)
        unsupported_reason =
            "view fields (origin/angles/fov/aspect/flags/viewport) were unreadable";
    else if (!pose_valid(original))
        unsupported_reason = "the rendered camera pose is not finite";
    else if (!std::isfinite(original_fov))
        unsupported_reason = "the rendered field of view is not finite";
    else if (width <= 0 || height <= 0)
        unsupported_reason = "the rendered viewport size is invalid";
    else if (flags & 2)
        unsupported_reason = "the alternate projection flag is set";
    if (unsupported_reason) {
        fault = 11;
        char unsupported_message[224]{};
        std::snprintf(unsupported_message, sizeof(unsupported_message),
                      "Native camera unsupported on this view: %s; native camera released.",
                      unsupported_reason);
        finish(State::Fault, fault, unsupported_message);
        return;
    }
    // Checked after the heartbeat expiry above, so an expired lease still
    // releases first in both Replay and Stage sessions.
    if (!session_matches(c.demo_name, demo_ok, demo)) {
        fault = 12;
        finish(State::Fault, fault,
               stage_command ? "A replay started during the stage session; native camera released."
                             : "Replay changed, stopped or is seeking; native camera released.");
        return;
    }
    if (command->manual) {
        auto editor = editor_snapshot();
        if (!editor.input_available) {
            fault = 19;
            finish(
                State::Fault, fault,
                "Native raw-input interception is unavailable; original game input remains available. Export diagnostics and restart the editing session.");
            return;
        }
        // The worker may read a fresh camera command just after reading an older
        // EditorConfig. DX11 can also still be attaching/recreating its first view.
        // These are pending states, not permanent camera faults. The controller
        // bounds startup waiting and cancels on timeout; no view is written here.
        if (!editor.enabled || !editor.overlay_available) {
            finish(State::Starting, 0,
                   !editor.enabled ? "Waiting for native editor configuration."
                                   : "Waiting for the DirectX 11 editor panel.");
            return;
        }
        // Attach preview: input edits the local offsets and the camera is
        // composed from the live target. Snap (free camera only) stores offsets
        // that reproduce the current pose; both publish through the result
        // block for the editor to persist on the selected key.
        EditorAttachConfig preview_config{};
        const bool have_preview_config = editor_attach_config(preview_config);
        const bool picker_requested = have_preview_config && (preview_config.flags & 8);
        const bool preview_flag =
            have_preview_config && (preview_config.flags & 4) && !picker_requested;
        auto preview = std::atomic_load(&gAttachPreview);
        static AttachSmoothing preview_smoothing;
        static AttachSampleFilters preview_filters;
        static CameraPose preview_offsets;
        static std::array<double, 3> preview_free_aim_base{};
        static bool preview_free_aim_active = false;
        static std::uint32_t preview_seed = 0;
        static AttachPreviewContinuity preview_continuity;
        static std::array<double, 6> preview_published{};
        static std::uint32_t snap_seen = 0;
        const bool snap_requested = preview_config.snap_request != snap_seen;
        const bool manual_mode = c.mode == std::uint32_t(Mode::Manual);
        const bool preview_current = preview && preview->sequence == preview_config.sequence &&
                                     preview->camera_command == c.command;
        // Returning from the game's UI may have reconstructed the replay pawn.
        // Wait for the worker to revalidate this command's target rather than
        // faulting on the old cache (or permanently rejecting the picker).
        if (picker_requested && !preview_current) {
            finish(State::Starting, 0, "Refreshing the selected player's skeleton.");
            return;
        }
        const auto picker_editor = editor_snapshot();
        double picker_fov = original_fov;
        if (c.flags & kAspect)
            picker_fov =
                360 / 3.14159265358979323846 *
                std::atan(std::tan((lens_pinned ? pinned_fov : original_fov) *
                                   3.14159265358979323846 / 360) *
                          manual_pose[6] / (lens_pinned ? pinned_aspect : original_aspect));
        std::array<double, 6> picker_offsets{};
        bool picker_attached_preview = false;
        std::copy(std::begin(preview_config.offset), std::end(preview_config.offset),
                  picker_offsets.begin());
        const bool picker_active =
            picker_camera(preview_config.sequence, c.command, picker_requested,
                          manual_mode && (demo.paused || stage_command) && !demo.seeking &&
                              picker_editor.enabled &&
                              picker_editor.ready && picker_editor.owner == EditorOwner::Panel &&
                              !picker_editor.playing && !picker_editor.busy,
                          manual_pose, picker_fov, picker_offsets, sample_picker,
                          preview_current ? const_cast<AttachPreview*>(preview.get()) : nullptr,
                          &picker_attached_preview, (preview_config.hide & 2) != 0, demo.tick,
                          (preview_config.hide & 4) != 0, (preview_config.hide & 8) != 0);
        if (picker_active)
            player_capture::set_hidden_handle(
                picker_attached_preview && (preview_config.hide & 1) ? preview_config.handle : 0,
                4);
        if (preview_flag && manual_mode && (!preview_current || !preview->cache.ready)) {
            player_capture::set_hidden_handle(0, 4);
            if (!preview_current) {
                finish(State::Starting, 0, "Resolving the selected attach camera.");
            } else {
                fault = 41;
                finish(State::Fault, fault,
                       preview->cache.error ? preview->cache.error
                                            : "The selected attach camera could not be resolved.");
            }
            return;
        }
        const bool preview_active =
            preview_current && preview->cache.ready && preview_flag && manual_mode;
        if (!preview_active) {
            preview_filters.reset();
            preview_continuity.reset();
            preview_free_aim_active = false;
        }
        if (snap_requested && !picker_active && !preview_active && preview_current &&
            preview->cache.ready && manual_mode && (demo.paused || stage_command) &&
            !demo.seeking) {
            snap_seen = preview_config.snap_request;
            AttachSample snap_sample{};
            const char* snap_error = nullptr;
            AttachSegment snap_segment{};
            snap_segment.point = preview->point;
            snap_segment.bone_hash = preview->bone_hash;
            std::array<double, 6> snapped{};
            if (!attach_runtime::sample(preview->schema, preview->cache, snap_segment, snap_sample,
                                        snap_error))
                publish_attach_result(*preview, {}, kAttachSnapUnreadable);
            else if (!attach_snap_offsets(snap_sample, manual_pose, snapped, true,
                                          (preview_config.hide & 8) != 0))
                publish_attach_result(*preview, {}, kAttachSnapTooFar);
            else
                publish_attach_result(*preview, snapped);
        }
        if (preview_active) {
            bool preview_dirty = false;
            const bool continued = preview_continuity.observe(*preview, preview_config,
                                                               picker_editor.selected_camera);
            const bool preview_reseeded = !continued || preview_seed != preview->sequence;
            if (preview_reseeded) {
                preview_seed = preview->sequence;
                for (int index = 0; index < 6; ++index)
                    preview_offsets[index] = preview->authored[index];
                preview_offsets[6] = manual_pose[6];
                if (!continued) {
                    preview_smoothing.reset();
                    preview_filters.reset();
                }
                preview_dirty = true;
            }
            AttachSample preview_sample{};
            const char* preview_error = nullptr;
            AttachSegment segment{};
            segment.point = preview->point;
            segment.bone_hash = preview->bone_hash;
            segment.flags = ((preview_config.hide & 2) ? 4u : 0u) |
                            ((preview_config.hide & 4) ? 8u : 0u) |
                            ((preview_config.hide & 8) ? 16u : 0u) |
                            ((preview_config.hide & 16) ? kAttachDeadEyesHold : 0u) |
                            ((preview_config.hide & 32) ? kAttachDeadEyesRagdoll : 0u) |
                            ((preview_config.hide & 64) ? kAttachFreeAim : 0u);
            segment.smoothing = preview->smoothing;
            for (int index = 0; index < 6; ++index)
                segment.offset[index] = preview_offsets[index];
            const bool preview_ok = attach_runtime::sample(preview->schema, preview->cache, segment,
                                                           preview_sample, preview_error);
            const std::uint8_t preview_life =
                preview_ok ? attach_runtime::read_life_state(preview->schema, preview->cache) : 2u;
            if (!preview_filters.dead_eyes.apply(segment, preview_ok, preview_life, real_delta,
                                                 preview_sample)) {
                fault = 41;
                finish(State::Fault, fault,
                       preview_error ? preview_error
                                     : "The attach preview sample was unavailable.");
                return;
            }
            if (!preview_filters.dead_eyes.latched) {
                rendered_attach_sample(0, preview, &preview->cache, preview->schema, segment,
                                       preview_sample, now, status.frame_count, demo.tick,
                                       demo.paused);
            }
            preview_filters.apply(preview_sample, demo.paused, demo.tick, demo.time, demo.interval);
            const bool free_aim = (segment.flags & kAttachFreeAim) != 0;
            if (free_aim && (!continued || !preview_free_aim_active)) {
                // Capture the world orientation base once on Free-Aim entry so
                // preview_offsets[3..5] applies once per frame rather than
                // integrating into manual_pose every frame.
                for (int axis = 0; axis < 3; ++axis)
                    preview_free_aim_base[axis] =
                        std::remainder(manual_pose[axis + 3] - preview_offsets[axis + 3], 360.0);
                preview_free_aim_active = true;
            } else if (!free_aim) {
                preview_free_aim_active = false;
            }
            {
                CameraPose pre_flight = manual_pose;
                if (free_aim)
                    for (int axis = 0; axis < 3; ++axis)
                        pre_flight[axis + 3] = preview_free_aim_base[axis];
                if (!resolve_attach_pose(preview_sample, segment, pre_flight)) {
                    fault = 42;
                    finish(State::Fault, fault, "The attach preview pose check failed.");
                    return;
                }
                // Movement follows the view the user actually saw, including
                // smoothing, while only input deltas change authored offsets.
                CameraPose flight_before = pre_flight;
                if (continued && !free_aim)
                    for (int axis = 3; axis < 6; ++axis)
                        flight_before[axis] = manual_pose[axis];
                // The target's aim can carry the view past the flight limit.
                // Start from the limit so only real input changes the offsets.
                flight_before[3] = flight_pitch(flight_before[3]);
                flight_before[6] = preview_offsets[6];
                CameraPose flight_after = flight_before;
                editor_integrate_flight(flight_after, real_delta);
                if (!attach_apply_camera_motion(preview_sample, segment, flight_before, flight_after,
                                                preview_offsets)) {
                    fault = 42;
                    finish(State::Fault, fault, "The attach preview motion check failed.");
                    return;
                }
                for (int index = 0; index < 6; ++index)
                    segment.offset[index] = preview_offsets[index];
            }
            CameraPose composed = manual_pose;
            if (free_aim)
                for (int axis = 0; axis < 3; ++axis)
                    composed[axis + 3] = preview_free_aim_base[axis];
            if (!resolve_attach_view(preview_sample, segment, composed, preview_smoothing,
                                     real_delta)) {
                fault = 42;
                finish(State::Fault, fault, "The attach preview pose check failed.");
                return;
            }
            manual_pose = composed;
            player_capture::set_hidden_handle(
                (preview_config.hide & 1) ? preview_sample.target.handle : 0, 3);
            for (int index = 0; index < 6; ++index)
                preview_dirty = preview_dirty ||
                                std::abs(preview_offsets[index] - preview_published[index]) > 0.001;
            if (preview_dirty) {
                for (int index = 0; index < 6; ++index)
                    preview_published[index] = preview_offsets[index];
                publish_attach_result(*preview, preview_published);
            }
        } else if (manual_mode && !picker_active) {
            player_capture::set_hidden_handle(0, 4);
            // A level-view request applies to this live manual pose only, in the
            // same frame that renders it. The attach-preview branch above stays
            // untouched so authored offset roll is preserved.
            editor_apply_level_view(manual_pose);
            // F8 middle-mouse orbit / pan / dolly lands on the same live pose,
            // so releasing it leaves the camera exactly where it was dropped.
            editor_apply_orbit_view(manual_pose);
            // Camera-preview PiP Jump / Swap lands on the same live pose. A
            // captured preview lens is re-fit onto the pinned lens through the
            // framing channel so the main view shows the PiP's exact FOV.
            double jump_lens = 0.0;
            if (editor_apply_pip_jump(manual_pose, jump_lens) && jump_lens > 0.0 && lens_pinned &&
                (c.flags & kAspect)) {
                const double framing = camera_pip::framing_for_fov(
                    camera_pip::pip_horizontal_fov(manual_pose, jump_lens, pinned_fov,
                                                   pinned_aspect, true),
                    pinned_fov, pinned_aspect);
                if (framing > 0.0)
                    manual_pose[6] = framing;
            }
            editor_integrate_flight(manual_pose, real_delta);
            if (const auto w2cam = editor_wave2_camera()) {
                if (w2cam->collision_guard()) {
                    double xyz_d[3]{manual_pose[0], manual_pose[1], manual_pose[2]};
                    apply_wave2_collision_guard(xyz_d, *w2cam);
                    manual_pose[0] = xyz_d[0];
                    manual_pose[1] = xyz_d[1];
                    manual_pose[2] = xyz_d[2];
                }
            }
        }
        double lock_lens = 0.0;
        double manual_focus_override = -1.0;
        cinema::Settings manual_cine{};
        const bool have_manual_cine = editor_cinema_config(manual_cine);
        scene_sandbox_runtime::set_cinema_targets(
            have_manual_cine && manual_cine.look_at_enabled() &&
                    !cinema::is_replay_hero_uid(manual_cine.look_at_uid)
                ? manual_cine.look_at_uid
                : 0u,
            have_manual_cine && manual_cine.focus_enabled() &&
                    !cinema::is_replay_hero_uid(manual_cine.focus_uid)
                ? manual_cine.focus_uid
                : 0u);
        const bool panel_view = manual_mode && !picker_active && !preview_active &&
                                editor_owner() == EditorOwner::Panel &&
                                (demo.paused || stage_command);
        // Stage Collab Follow: the rendered pose rides the followed peer's
        // published camera, eased every rendered frame (frame-rate
        // independent exponential damping) so a 10 Hz network feed plays back
        // at the display's own 60-240+ FPS. It wins over the local Anim
        // Camera Lock: the user is watching the followed peer's camera. A
        // stop leaves manual_pose exactly where the ride ended.
        static bool follow_active = false;
        static std::uint32_t follow_peer = 0;
        static std::uint64_t follow_command = 0;
        static double follow_pose[7]{};
        static double follow_last_time = 0.0;
        double follow_fov = 0.0;
        {
            const auto collab_snap = panel_view ? editor_collab_snapshot() : nullptr;
            const CollabPeer* followed =
                collab_snap && collab_snap->connected() && collab_snap->following()
                    ? collab_snap->find(collab_snap->follow_peer_id)
                    : nullptr;
            if (followed && !followed->self() && followed->camera_valid()) {
                double target[7]{};
                for (int i = 0; i < 6; ++i)
                    target[i] = followed->camera[std::size_t(i)];
                const double peer_fov = followed->camera[6];
                target[6] = peer_fov > 1.0 && peer_fov < 179.0
                                ? std::clamp(peer_fov, 10.0, 160.0)
                                : 90.0;
                bool finite = true;
                for (double v : target)
                    finite = finite && std::isfinite(v);
                if (finite) {
                    const double jump = std::sqrt(
                        (target[0] - follow_pose[0]) * (target[0] - follow_pose[0]) +
                        (target[1] - follow_pose[1]) * (target[1] - follow_pose[1]) +
                        (target[2] - follow_pose[2]) * (target[2] - follow_pose[2]));
                    const double gap = now - follow_last_time;
                    if (!follow_active || follow_peer != followed->peer_id ||
                        follow_command != c.command || gap > 0.5 || jump > 2000.0) {
                        // First frame on this peer (or a new session / teleport): snap.
                        for (int i = 0; i < 7; ++i)
                            follow_pose[i] = target[i];
                    } else {
                        const double dt = std::clamp(gap, 0.0, 0.1);
                        const double tau = std::clamp(double(collab_follow_tau()), 0.02, 0.25);
                        const double alpha = 1.0 - std::exp(-dt / tau);
                        for (int i = 0; i < 3; ++i)
                            follow_pose[i] += (target[i] - follow_pose[i]) * alpha;
                        for (int i = 3; i < 6; ++i)
                            follow_pose[i] += std::remainder(target[i] - follow_pose[i], 360.0) * alpha;
                        follow_pose[6] += (target[6] - follow_pose[6]) * alpha;
                    }
                    follow_active = true;
                    follow_peer = followed->peer_id;
                    follow_command = c.command;
                    follow_last_time = now;
                    for (int i = 0; i < 6; ++i)
                        manual_pose[std::size_t(i)] = follow_pose[i];
                    follow_fov = follow_pose[6];
                }
            } else {
                follow_active = false;
                follow_peer = 0;
                follow_command = 0;
            }
        }
        // Anim dock Camera Lock: the live paused manual pose follows the
        // compiled camera path at the Anim clock while scrubbing or playing
        // the dock (including Look-At, shake and rack focus). Only this
        // rendered pose changes; no camera session, lease, recording or Replay
        // playback state is touched.
        camera_pip::MainViewSource main_source{};
        const auto manual_phys_cfg = editor_phys_shake_config();
        const bool manual_phys_preview =
            manual_phys_cfg.physical_mode && manual_phys_cfg.active() &&
            (manual_phys_cfg.apply_mask & phys_shake_wire::kApplyPreview) != 0u;
        if (panel_view && follow_fov <= 0.0 && editor_anim_camera_lock()) {
            const auto clock = scene_sandbox_runtime::anim_clock();
            const auto viz = visualization_snapshot();
            // Without a published timeline the clock does not run: the dock's
            // published playhead (a camera key click) is the time then.
            double time = clock.time;
            if (!clock.running) {
                const auto timeline = editor_scene_anim_snapshot();
                time = timeline ? double(timeline->playhead) : 0.0;
            }
            CameraPose evaluated{};
            double lens = 0.0;
            // Camera cut strips: the cut-assembled camera, cutting instantly
            // at each strip (unless the dock previews the edited camera only).
            if (viz && viz->camera_count() &&
                viz->evaluate_playback(time, evaluated, &lens, editor_anim_camera_solo()) &&
                pose_valid(evaluated)) {
                main_source.locked = true;
                main_source.pose = evaluated;
                main_source.time = time;
                main_source.shaped =
                    (have_manual_cine &&
                     (manual_cine.look_at_enabled() || manual_cine.shake_enabled())) ||
                    manual_phys_preview;
                const double preview_fov =
                    (lens > 0.0)
                        ? ((c.flags & kAspect)
                               ? (2.0 * 180.0 / 3.14159265358979323846 *
                                  std::atan(lens * evaluated[6]))
                               : (360.0 / 3.14159265358979323846 * std::atan(lens)))
                        : (lens_pinned ? pinned_fov : double(original_fov));
                if (have_manual_cine || manual_phys_preview)
                    shape_with_cinema(manual_cine, time, evaluated, manual_focus_override,
                                      preview_fov, false);
                manual_pose = evaluated;
                lock_lens = lens;
            }
        }
        if (!pose_valid(manual_pose)) {
            fault = 16;
            finish(State::Fault, fault,
                   "Native flight produced an invalid camera; camera released.");
            return;
        }
        if (!lens_pinned) {
            pinned_fov = original_fov > 1.0 ? original_fov : 90.0;
            pinned_aspect = original_aspect > 0.01 ? original_aspect : 16.0 / 9.0;
            lens_pinned = true;
        }
        double fov = pinned_fov;
        if (follow_fov > 0.0) {
            // The followed peer's horizontal FOV, re-fit to this view's
            // aspect like the pinned lens. Clamp so an untrusted peer FOV can
            // never trip the aspect fault and release our local camera.
            constexpr double pi = 3.14159265358979323846;
            const double raw_fov =
                (c.flags & kAspect) ? 2 * 180 / pi *
                                          std::atan(std::tan(follow_fov * pi / 360) *
                                                    manual_pose[6] / pinned_aspect)
                                    : follow_fov;
            fov = std::isfinite(raw_fov) ? std::clamp(raw_fov, 2.0, 178.0) : pinned_fov;
        } else if (lock_lens > 0.0) {
            constexpr double pi = 3.14159265358979323846;
            fov = (c.flags & kAspect) ? (2 * 180 / pi * std::atan(lock_lens * manual_pose[6]))
                                      : (360 / pi * std::atan(lock_lens));
        } else if (c.flags & kAspect) {
            constexpr double pi = 3.14159265358979323846;
            fov =
                2 * 180 / pi *
                std::atan(std::tan(double(pinned_fov) * pi / 360) * manual_pose[6] / pinned_aspect);
        }
        if (!std::isfinite(fov) || fov <= 1 || fov >= 179) {
            fault = 17;
            finish(State::Fault, fault, "Native flight aspect is unsupported; camera released.");
            return;
        }
        // Camera-preview PiP (B-16): while Present runs a capture burst, this
        // view renders the preview camera into the engine's view setup only.
        // manual_pose, the published status / applied pose, the editor view,
        // the weather / lens clocks and confetti all stay on the main camera,
        // so guides, gizmos, Capture and Collab never see the preview.
        camera_pip::publish_lens_basis(pinned_fov, pinned_aspect, (c.flags & kAspect) != 0);
        camera_pip::publish_main_source(main_source);
        camera_pip::PipCameraTarget pip_target{};
        const bool pip_frame = panel_view && follow_fov <= 0.0 &&
                               camera_pip::override_target(pip_target) &&
                               pose_valid(pip_target.pose);
        // The preview camera's own Rack Focus only (never the main view's).
        double pip_focus_override = -1.0;
        double pip_fov = fov;
        if (pip_frame) {
            pip_fov = camera_pip::pip_horizontal_fov(pip_target.pose, pip_target.lens_scale,
                                                     pinned_fov, pinned_aspect,
                                                     (c.flags & kAspect) != 0);
            if (pip_target.apply_cinema && (have_manual_cine || manual_phys_preview))
                shape_with_cinema(manual_cine, pip_target.time, pip_target.pose,
                                  pip_focus_override, pip_fov, true);
            if (!user_exposure_lock())
                gPipExposureLock.engage();
            pip_view_now = true;
        } else {
            gPipExposureLock.restore();
        }
        // Preserve the selected preview lens/effects while manually reframing.
        // Clear any playback rack-focus override unless Anim Camera Lock owns it.
        gEffects.focus_override = pip_frame ? pip_focus_override : manual_focus_override;
        if (!gEffects.apply(gEffects.shot, gEffects.phase)) {
            fault = 35;
            char effect_fault[192]{};
            std::snprintf(effect_fault, sizeof(effect_fault), "Native DOF hold failed: %s",
                          gEffects.detail[0] ? gEffects.detail : "unknown cvar failure");
            finish(State::Fault, fault, effect_fault);
            return;
        }
        float xyz[3], angles[3];
        for (int i = 0; i < 3; ++i) {
            xyz[i] = float(manual_pose[i]);
            angles[i] = float(std::remainder(manual_pose[i + 3], 360.0));
        }
        double rendered_manual_fov = fov;
        static proj_follow_runtime::AttachAimingState preview_ads_state;
        if (!preview_active) {
            preview_ads_state.reset();
        } else if (!pip_frame) {
            const auto prj_cfg = editor_proj_follow_v2_config();
            if (prj_cfg.attach_aiming) {
                proj_follow_runtime::CameraFrame base_cam{};
                for (int i = 0; i < 3; ++i) {
                    base_cam.pos[i] = xyz[i];
                    base_cam.angles[i] = angles[i];
                }
                base_cam.fov = float(rendered_manual_fov);
                proj_follow_runtime::CameraFrame ads_cam{};
                const float w =
                    preview_ads_state.step(prj_cfg, hero_zoomed_now, float(real_delta), demo.paused,
                                           base_cam, float(raw_game_fov), ads_cam);
                if (w > 1e-6f) {
                    for (int i = 0; i < 3; ++i) {
                        xyz[i] = ads_cam.pos[i];
                        angles[i] = float(std::remainder(double(ads_cam.angles[i]), 360.0));
                    }
                    if (std::isfinite(ads_cam.fov) && ads_cam.fov > 1.0f && ads_cam.fov < 179.0f)
                        rendered_manual_fov = double(ads_cam.fov);
                }
            } else {
                preview_ads_state.reset();
            }
        }
        if (!pip_frame && !main_source.locked && !picker_active && manual_phys_cfg.physical_mode &&
            manual_phys_cfg.active() &&
            (manual_phys_cfg.apply_mask & phys_shake_wire::kApplyFreecam) != 0u) {
            double fxyz[3]{double(xyz[0]), double(xyz[1]), double(xyz[2])};
            double fpyr[3]{double(angles[0]), double(angles[1]), double(angles[2])};
            const double freecam_t =
                stage_session ? gStageWeatherWall : ((demo_ok && !demo.paused) ? demo.time : now);
            if (gFreecamPhysShake.apply(manual_phys_cfg, phys_shake_wire::kApplyFreecam, freecam_t,
                                        real_delta, rendered_manual_fov, fxyz, fpyr)) {
                if (std::isfinite(fxyz[0]) && std::isfinite(fxyz[1]) && std::isfinite(fxyz[2]) &&
                    std::isfinite(fpyr[0]) && std::isfinite(fpyr[1]) && std::isfinite(fpyr[2])) {
                    for (int i = 0; i < 3; ++i) {
                        xyz[i] = float(fxyz[i]);
                        angles[i] = float(std::remainder(fpyr[i], 360.0));
                    }
                }
            }
        } else {
            gFreecamPhysShake.reset();
        }
        if (pip_frame) {
            float pip_xyz[3], pip_angles[3];
            for (int i = 0; i < 3; ++i) {
                pip_xyz[i] = float(pip_target.pose[std::size_t(i)]);
                pip_angles[i] = float(std::remainder(pip_target.pose[std::size_t(i) + 3], 360.0));
            }
            camera_view::apply(gCameraCache, view, pip_xyz, pip_angles);
            if (c.flags & kAspect) {
                float value = float(pip_fov), aspect = float(pip_target.pose[6]);
                std::memcpy(reinterpret_cast<void*>(view + 0x498), &value, 4);
                std::memcpy(reinterpret_cast<void*>(view + gCameraCache.view_layout.aspect),
                            &aspect, 4);
            }
            camera_pip::publish_rendered_fov(pip_fov);
        } else {
            double applied_fov_manual = rendered_manual_fov;
            const double asp_manual = (c.flags & kAspect) && manual_pose[6] > 0.1
                                          ? manual_pose[6]
                                          : (original_aspect > 0.1 ? double(original_aspect)
                                                                   : (16.0 / 9.0));
            apply_optical_camera_offset(xyz, angles, applied_fov_manual, asp_manual);
            camera_view::apply(gCameraCache, view, xyz, angles);
            if (c.flags & kAspect) {
                float value = float(applied_fov_manual), aspect = float(manual_pose[6]);
                std::memcpy(reinterpret_cast<void*>(view + 0x498), &value, 4);
                std::memcpy(reinterpret_cast<void*>(view + gCameraCache.view_layout.aspect),
                            &aspect, 4);
            } else if (std::abs(applied_fov_manual - fov) > 1e-4) {
                float value = float(applied_fov_manual);
                std::memcpy(reinterpret_cast<void*>(view + 0x498), &value, 4);
            }
        }
        camera_pip::note_view(pip_frame, pip_target.burst_id);
        for (int i = 0; i < 7; ++i)
            status.applied_pose[i] = manual_pose[i];
        status.applied_fov = rendered_manual_fov;
        if (!pip_frame) {
            confetti::Camera confetti_camera{
                {xyz[0], xyz[1], xyz[2]}, {angles[0], angles[1], angles[2]},
                float(rendered_manual_fov)};
            publish_weather_clock(demo, confetti_camera, -1.0, stage_command);
            const WeatherFrameClock particles = weather_frame_clock(demo, stage_command, -1.0);
            confetti::on_frame(particles.time, particles.playing, particles.seeking,
                               &confetti_camera, confetti_enabled, confetti_height,
                               confetti_despawn, confetti_preset, confetti_intensity);
        }
        finish(State::Armed, 0,
               c.mode == std::uint32_t(Mode::Manual)
                   ? "Native free camera updates each rendered main view."
                   : "Native manual camera held for capture or playback handoff.");
        return;
    }
    if (!command->path || command->path->empty()) {
        fault = 13;
        finish(State::Fault, fault, "No valid native path was loaded.");
        return;
    }
    if (c.mode == std::uint32_t(Mode::Hold) || c.mode == std::uint32_t(Mode::HoldCurrent)) {
        anchor = demo.time;
        real_anchor = now;
        last_game = demo.time;
        last_tick = demo.tick;
        last_idle_record = demo.idle_record;
    } else if (!completed) {
        const speed_curve::Map* curve =
            command->shot && command->shot->has_speed && !(c.flags & kGamePov)
                ? &command->shot->speed
                : nullptr;
        const std::uint32_t stage_sub =
            player_capture::is_capture_active() ? editor_stage_shutter_sub_steps() : 1u;
        const std::uint32_t step_fps =
            stage::step_fps(video::fixed_step_fps(), editor_stage_fixed_step_fps(), stage_sub);
        if (stage_command) {
            // No replay clock: QPC in real time, speed / fps per admitted view
            // while a fixed-step export records. Never gated on a demo tick. A
            // standalone Players pass runs without the native recorder, so the
            // rate Dolly published for the Stage export holds the clock instead.
            // A speed curve maps the same output clock through the curve.
            phase = curve ? stage_clock.advance_mapped(phase, now, *curve, step_fps)
                          : stage_clock.advance(phase, now, c.speed, step_fps);
        } else if (c.flags & kFrozen) {
            if (!demo.paused || demo.tick != last_tick) {
                fault = 14;
                finish(State::Fault, fault, "The replay moved during frozen native playback.");
                return;
            }
            phase = curve ? curve->shot_time(curve->out_time(play_base) + (now - real_anchor))
                          : play_base + (now - real_anchor) * c.speed;
        } else {
            if (!demo.paused) {
                double delta = demo.time - last_game;
                // Python drives demo_timescale along the curve, so the replay
                // may run as fast as the curve's fastest speed.
                const double fastest = curve ? curve->max_speed() : double(c.speed);
                double permitted = std::max(.25, real_delta * fastest * 3 + 2 * demo.interval);
                if (delta < -2 * demo.interval || delta > permitted || demo.tick < last_tick ||
                    demo.tick - last_tick > 128) {
                    fault = 15;
                    finish(State::Fault, fault,
                           "Replay time jumped during native playback; camera released.");
                    return;
                }
                if (!started && demo.idle_record) {
                    // Still finishing the paused idle keepalive tail before the first live
                    // replay tick arrives: hold phase at play_base so frame 1 never jumps.
                    anchor = demo.time;
                } else {
                    if (!started && last_idle_record && demo.tick >= 0 && demo.interval > 0) {
                        // First active tick after an idle keepalive: stream_view_time moves
                        // from N.0 straight to (N+1)+fraction. Re-anchor at the start of tick
                        // N+1 so phase advances smoothly by fraction*interval instead of
                        // jumping a whole +1.0 tick (+15.6 ms) on frame 1.
                        const double tick_start = double(demo.tick) * demo.interval;
                        if (tick_start > anchor && tick_start <= demo.time + 1e-6)
                            anchor = tick_start;
                    }
                    started = true;
                    phase = std::max(phase, play_base + demo.time - anchor);
                }
            } else if (!started) {
                anchor = demo.time;
            }
            last_game = demo.time;
            last_tick = demo.tick;
            last_idle_record = demo.idle_record;
        }
        if (phase >= command->path->duration()) {
            phase = command->path->duration();
            completed = true;
        }
        // A curved fixed-step take: the next frame's engine step follows the
        // curve at the phase this frame really has.
        if (curve && step_fps && !completed && c.mode == std::uint32_t(Mode::Play) &&
            !gHostFramerateStep.write(curved_host_framerate(*curve, phase, step_fps))) {
            fault = 43;
            finish(State::Fault, fault,
                   "Speed curve export could not drive host_framerate; export at a constant "
                   "speed.");
            return;
        }
    }
    if (c.flags & kGamePov) {
        const float pov_fov = apply_follow_fov_override();
        float pov_xyz[3]{original_xyz[0], original_xyz[1], original_xyz[2]};
        float pov_ang[3]{original_angles[0], original_angles[1], original_angles[2]};
        const bool proj_on = apply_follow_projectile_override(pov_xyz, pov_ang, pov_fov);
        const double pov_t =
            (c.mode == std::uint32_t(Mode::Play)) ? phase : ((demo_ok && demo.playing) ? demo.time : now);
        apply_spectate_pov_and_shake(pov_xyz, pov_ang, pov_fov, pov_t, proj_on);
        for (int i = 0; i < 3; ++i) {
            status.applied_pose[i] = pov_xyz[i];
            status.applied_pose[i + 3] = pov_ang[i];
        }
        status.applied_fov = pov_fov;
        confetti::Camera camera{{pov_xyz[0], pov_xyz[1], pov_xyz[2]},
                                {pov_ang[0], pov_ang[1], pov_ang[2]},
                                pov_fov};
        publish_weather_clock(demo, camera, c.mode == std::uint32_t(Mode::Play) ? phase : -1.0,
                              stage_command);
        const WeatherFrameClock particles = weather_frame_clock(
            demo, stage_command, c.mode == std::uint32_t(Mode::Play) ? phase : -1.0);
        confetti::on_frame(particles.time, particles.playing, particles.seeking, &camera,
                           confetti_enabled, confetti_height, confetti_despawn, confetti_preset,
                           confetti_intensity);
        player_capture::set_hidden_handles(0, 0, 5);
        if (c.mode == std::uint32_t(Mode::Play)) {
            const video::CameraSample rendered{
                {pov_xyz[0], pov_xyz[1], pov_xyz[2]},
                {pov_ang[0], pov_ang[1], pov_ang[2]},
                pov_fov};
            video::publish_path_replay_time(true, phase, completed, &rendered);
            player_capture::publish_replay_time(phase, completed);
        }
        finish(completed ? State::Completed
                         : (c.mode == std::uint32_t(Mode::Play) ? State::Playing : State::Armed),
               0, completed ? "POV segment finished." : "Game spectator owns the POV camera.");
        return;
    }
    CameraPose applied{};
    double authored_lens = 0;
    if (!command->path->evaluate(phase, applied, &authored_lens) || !pose_valid(applied)) {
        fault = 16;
        finish(State::Fault, fault, "Native path returned an invalid camera.");
        return;
    }
    // Attach camera: an enabled segment replaces the evaluated pose. The worker
    // resolved the target when the command arrived; a missing target, offset
    // block or identity check faults instead of rendering a guessed camera.
    // Each source keeps its own filter through the blend and arrival. Sharing
    // one filter would jump when two keys use different offsets on one hero.
    static std::array<AttachSmoothing, AttachTrack::max_segments> attach_smoothing;
    static std::array<AttachSampleFilters, AttachTrack::max_segments> sample_filters;
    static proj_follow_runtime::AttachAimingState play_ads_state;
    static std::uint32_t smoothing_command = 0;
    static double smoothing_phase = 0;
    if (smoothing_command != c.command || phase < smoothing_phase) {
        for (auto& filter : attach_smoothing)
            filter.reset();
        for (auto& filters : sample_filters)
            filters.reset();
        play_ads_state.reset();
        gPathPhysShake.reset();
        smoothing_command = c.command;
    }
    smoothing_phase = phase;
    const AttachSegment* attach_segment = command->shot ? command->shot->attach.at(phase) : nullptr;
    const CameraPose free_pose = applied;
    std::uint32_t hidden_current = 0, hidden_arriving = 0;
    if (attach_segment && (attach_segment->flags & 1)) {
        EditorAttachConfig attach_config{};
        const auto segment_index =
            std::size_t(attach_segment - command->shot->attach.segments().data());
        const auto cache =
            segment_index < command->attach.size() ? command->attach[segment_index] : nullptr;
        if (!cache || !editor_attach_config(attach_config)) {
            fault = 40;
            finish(State::Fault, fault,
                   "Attach camera offsets are not available; reconnect the editor session.");
            return;
        }
        AttachSample attach_sample{};
        const char* attach_error = nullptr;
        const auto attach_offsets = attach_runtime::offsets_from(attach_config);
        const bool attach_ok = attach_runtime::sample(attach_offsets, *cache, *attach_segment,
                                                      attach_sample, attach_error);
        const std::uint8_t attach_life =
            attach_ok ? attach_runtime::read_life_state(attach_offsets, *cache) : 2u;
        if (!sample_filters[segment_index].dead_eyes.apply(*attach_segment, attach_ok, attach_life,
                                                           real_delta, attach_sample)) {
            fault = 41;
            finish(State::Fault, fault,
                   attach_error ? attach_error : "The attach camera sample was unavailable.");
            return;
        }
        if (!sample_filters[segment_index].dead_eyes.latched) {
            rendered_attach_sample(0, command, cache.get(), attach_offsets, *attach_segment,
                                   attach_sample, now, status.frame_count, demo.tick, demo.paused);
        }
        sample_filters[segment_index].apply(attach_sample, demo.paused, demo.tick, demo.time,
                                            demo.interval);
        CameraPose resolved = applied;
        if (!resolve_attach_view(attach_sample, *attach_segment, resolved,
                                 attach_smoothing[segment_index], real_delta)) {
            fault = 42;
            finish(State::Fault, fault, "The attach camera identity or pose check failed.");
            return;
        }
        applied = resolved;
        hidden_current = (attach_segment->flags & 2) ? attach_sample.target.handle : 0;
    }
    double blend_weight = 0;
    const auto arriving =
        command->shot ? command->shot->attach.arriving(phase, blend_weight) : nullptr;
    if (arriving) {
        CameraPose destination = free_pose;
        if (arriving->flags & 1) {
            EditorAttachConfig config{};
            const auto index = std::size_t(arriving - command->shot->attach.segments().data());
            const auto cache = index < command->attach.size() ? command->attach[index] : nullptr;
            AttachSample sample{};
            const char* error = nullptr;
            if (!cache || !editor_attach_config(config)) {
                fault = 42;
                finish(State::Fault, fault, "The arriving camera source could not be resolved.");
                return;
            }
            const auto arr_offsets = attach_runtime::offsets_from(config);
            const bool arr_ok =
                attach_runtime::sample(arr_offsets, *cache, *arriving, sample, error);
            const std::uint8_t arr_life =
                arr_ok ? attach_runtime::read_life_state(arr_offsets, *cache) : 2u;
            if (!sample_filters[index].dead_eyes.apply(*arriving, arr_ok, arr_life, real_delta,
                                                       sample)) {
                fault = 42;
                finish(State::Fault, fault,
                       error ? error : "The arriving camera source could not be resolved.");
                return;
            }
            if (!sample_filters[index].dead_eyes.latched) {
                rendered_attach_sample(1, command, cache.get(), arr_offsets, *arriving, sample, now,
                                       status.frame_count, demo.tick, demo.paused);
            }
            sample_filters[index].apply(sample, demo.paused, demo.tick, demo.time, demo.interval);
            if (!resolve_attach_view(sample, *arriving, destination, attach_smoothing[index],
                                     real_delta)) {
                fault = 42;
                finish(State::Fault, fault, "The arriving camera pose check failed.");
                return;
            }
            hidden_arriving = (arriving->flags & 2) ? sample.target.handle : 0;
        }
        applied = blend_attach_poses(applied, destination, blend_weight);
    }
    // D1-4: Smooth Attach Aiming (ADS) sub-framing when target hero zooms/aims.
    double ads_fov_override = 0.0;
    {
        const bool attach_now = (attach_segment && (attach_segment->flags & 1)) ||
                                (arriving && (arriving->flags & 1));
        const auto prj_cfg = editor_proj_follow_v2_config();
        if (attach_now && prj_cfg.attach_aiming) {
            constexpr double kPi = 3.14159265358979323846;
            const double base_pin_fov =
                authored_lens > 0.0
                    ? (360.0 / kPi * std::atan(authored_lens))
                    : (lens_pinned ? pinned_fov : (original_fov > 1.0 ? original_fov : 90.0));
            const double base_pin_asp =
                authored_lens > 0.0
                    ? 1.0
                    : (lens_pinned ? pinned_aspect
                                   : (original_aspect > 0.01 ? original_aspect : 16.0 / 9.0));
            const double base_fov =
                (c.flags & kAspect)
                    ? (2.0 * 180.0 / kPi *
                       std::atan(std::tan(base_pin_fov * kPi / 360.0) * applied[6] / base_pin_asp))
                    : base_pin_fov;
            proj_follow_runtime::CameraFrame base_cam{};
            for (int i = 0; i < 3; ++i) {
                base_cam.pos[i] = float(applied[std::size_t(i)]);
                base_cam.angles[i] = float(applied[std::size_t(i) + 3]);
            }
            base_cam.fov = (std::isfinite(base_fov) && base_fov > 1.0 && base_fov < 179.0)
                               ? float(base_fov)
                               : 90.0f;
            proj_follow_runtime::CameraFrame ads_cam{};
            const float ads_w =
                play_ads_state.step(prj_cfg, hero_zoomed_now, float(real_delta), demo.paused,
                                    base_cam, float(raw_game_fov), ads_cam);
            if (ads_w > 1e-6f) {
                CameraPose shaped = applied;
                for (int i = 0; i < 3; ++i) {
                    shaped[std::size_t(i)] = double(ads_cam.pos[i]);
                    shaped[std::size_t(i) + 3] = double(ads_cam.angles[i]);
                }
                if (pose_valid(shaped))
                    applied = shaped;
                if (std::isfinite(ads_cam.fov) && ads_cam.fov > 1.0f && ads_cam.fov < 179.0f)
                    ads_fov_override = double(ads_cam.fov);
            }
        } else {
            play_ads_state.reset();
        }
    }
    // Cinematography, after the path and attach: Look-At turns the camera
    // toward its target (roll kept), then the procedural shake breathes on
    // top in the camera's own basis. The shot's compiled DLYSHOT4 settings
    // win; a shot without them follows the published editor settings.
    cinema::Settings cine{};
    const bool cine_on = command->shot && command->shot->has_cinema
                             ? (cine = command->shot->cinema, true)
                             : editor_cinema_config(cine);
    scene_sandbox_runtime::set_cinema_targets(
        cine_on && cine.look_at_enabled() && !cinema::is_replay_hero_uid(cine.look_at_uid)
            ? cine.look_at_uid
            : 0u,
        cine_on && cine.focus_enabled() && !cinema::is_replay_hero_uid(cine.focus_uid)
            ? cine.focus_uid
            : 0u);
    static cinema::RackFocusFilter rack_focus;
    static std::uint32_t rack_command = 0;
    static double rack_phase = 0;
    // The pull runs on rendered shot time (phase / playback speed), the same
    // clock the AE / USD export filters on, so a slow capture matches.
    double rack_dt = 0;
    if (rack_command != c.command || phase < rack_phase) {
        rack_focus.reset();
        rack_command = c.command;
    } else if (command->shot && command->shot->has_speed) {
        // A speed curve: rendered time is the output time between the phases.
        rack_dt = command->shot->speed.out_time(phase) - command->shot->speed.out_time(rack_phase);
    } else if (c.speed > 0) {
        rack_dt = (phase - rack_phase) / double(c.speed);
    }
    rack_phase = phase;
    gEffects.focus_override = -1;
    bool rack_sampled = false;
    const auto w2cam_play = editor_wave2_camera();
    const bool w2_play_on = w2cam_play && (w2cam_play->mod_count > 0 || w2cam_play->collision_guard());
    const auto phys_play_cfg = editor_phys_shake_config();
    const bool phys_play_on =
        phys_play_cfg.physical_mode && phys_play_cfg.active() &&
        (phys_play_cfg.apply_mask & phys_shake_wire::kApplyPaths) != 0u;
    if (cine_on || w2_play_on || phys_play_on) {
        double xyz_d[3]{applied[0], applied[1], applied[2]};
        double pyr[3]{applied[3], applied[4], applied[5]};
        double target[3]{};
        if (cine_on && cine.look_at_enabled() &&
            cinema_anchor(cine.look_at_uid, cine.look_at_anchor, phase, target)) {
            for (int i = 0; i < 3; ++i)
                target[i] += cine.look_at_offset[std::size_t(i)];
            cinema::apply_look_at(xyz_d, pyr, target, cine.look_at_weight);
        }
        if (phys_play_cfg.physical_mode) {
            if (phys_play_on) {
                constexpr double kPi = 3.14159265358979323846;
                double shake_fov = ads_fov_override;
                if (!(shake_fov > 1.0 && shake_fov < 179.0)) {
                    const double sp_fov =
                        authored_lens > 0.0
                            ? (360.0 / kPi * std::atan(authored_lens))
                            : (lens_pinned ? pinned_fov
                                           : (original_fov > 1.0 ? original_fov : 90.0));
                    const double sp_asp =
                        authored_lens > 0.0
                            ? 1.0
                            : (lens_pinned ? pinned_aspect
                                           : (original_aspect > 0.01 ? original_aspect : 16.0 / 9.0));
                    shake_fov =
                        (c.flags & kAspect)
                            ? (2.0 * 180.0 / kPi *
                               std::atan(std::tan(sp_fov * kPi / 360.0) * applied[6] / sp_asp))
                            : sp_fov;
                }
                if (!std::isfinite(shake_fov) || shake_fov <= 1.0 || shake_fov >= 179.0)
                    shake_fov = 90.0;
                gPathPhysShake.apply(phys_play_cfg, phys_shake_wire::kApplyPaths, phase,
                                     rack_dt > 0.0 ? rack_dt : real_delta, shake_fov, xyz_d, pyr);
            } else {
                gPathPhysShake.reset();
            }
        } else {
            gPathPhysShake.reset();
            if (cine_on && cine.shake_enabled())
                cinema::apply_shake(xyz_d, pyr, cinema::evaluate_shake_at(cine, phase));
        }
        if (w2cam_play) {
            if (w2cam_play->mod_count > 0)
                wave2::apply_camera_modifiers(*w2cam_play, phase, xyz_d, pyr);
            if (w2cam_play->collision_guard())
                apply_wave2_collision_guard(xyz_d, *w2cam_play);
        }
        CameraPose shaped = applied;
        for (int i = 0; i < 3; ++i) {
            shaped[std::size_t(i)] = xyz_d[i];
            shaped[std::size_t(i) + 3] = pyr[i];
        }
        if (pose_valid(shaped))
            applied = shaped;
        // Rack focus: camera -> target distance, pulled with the shot's
        // smoothing on rendered time, drives the Citadel focus distance.
        if (cine_on && cine.focus_enabled() &&
            cinema_anchor(cine.focus_uid, cine.focus_anchor, phase, target)) {
            const double camera[3]{applied[0], applied[1], applied[2]};
            gEffects.focus_override =
                rack_focus.sample(cinema::rack_focus_distance(camera, target, cine.focus_offset),
                                  rack_dt, cine.focus_smoothing);
            rack_sampled = true;
        }
    } else {
        gPathPhysShake.reset();
    }
    if (!rack_sampled)
        rack_focus.reset();
    dolly::post_fx_runtime::publish_rack_focus(gEffects.focus_override, rack_sampled);
    player_capture::set_hidden_handles(hidden_current, hidden_arriving, 5);
    if (authored_lens > 0) {
        // Captured lens metadata survives replay restarts and game-camera
        // changes. Keep it for subsequent manual editing of this view too.
        pinned_aspect = 1.0;
        pinned_fov = 360 / 3.14159265358979323846 * std::atan(authored_lens);
        lens_pinned = true;
    }
    if (!lens_pinned) {
        pinned_fov = original_fov > 1.0 ? original_fov : 90.0;
        pinned_aspect = original_aspect > 0.01 ? original_aspect : 16.0 / 9.0;
        lens_pinned = true;
    }
    double fov = pinned_fov;
    if (c.flags & kAspect) {
        // SetUpView has already scaled the original camera FOV by current aspect.
        // Replace that factor, preserving the game's base lens and viewport ratio.
        constexpr double pi = 3.14159265358979323846;
        fov = 2 * 180 / pi *
              std::atan(std::tan(double(pinned_fov) * pi / 360) * applied[6] / pinned_aspect);
        if (!std::isfinite(fov) || fov <= 1 || fov >= 179) {
            fault = 17;
            finish(State::Fault, fault, "Native aspect produced an unsupported field of view.");
            return;
        }
    }
    if (ads_fov_override > 1.0 && ads_fov_override < 179.0)
        fov = ads_fov_override;
    // DOF render-graph construction reads these cvars after main-view setup.
    // Apply the same phase as XYZ/angles, using the native typed setter.
    if (!gEffects.apply(command->shot, phase)) {
        fault = 35;
        char effect_fault[192]{};
        std::snprintf(effect_fault, sizeof(effect_fault), "Native DOF failed: %s; %s",
                      gEffects.detail[0] ? gEffects.detail : "unknown cvar failure",
                      gEffects.count ? "restoring originals." : "no cvar originals were held.");
        finish(State::Fault, fault, effect_fault);
        return;
    }
    float xyz[3], angles[3];
    for (int i = 0; i < 3; ++i) {
        xyz[i] = float(applied[i]);
        angles[i] = float(std::remainder(applied[i + 3], 360.0));
    }
    // C2-1/C2-2: Thin-lens optical aperture origin shift + conservative FOV overscan.
    double applied_fov_live = fov;
    {
        const double asp_live = (c.flags & kAspect) && applied[6] > 0.1
                                    ? applied[6]
                                    : (original_aspect > 0.1 ? double(original_aspect)
                                                             : (16.0 / 9.0));
        apply_optical_camera_offset(xyz, angles, applied_fov_live, asp_live);
    }
    // The verified callback owns this live main-view object at this point.
    camera_view::apply(gCameraCache, view, xyz, angles);
    if (c.flags & kAspect) {
        float value = float(applied_fov_live), aspect = float(applied[6]);
        std::memcpy(reinterpret_cast<void*>(view + 0x498), &value, 4);
        std::memcpy(reinterpret_cast<void*>(view + gCameraCache.view_layout.aspect), &aspect, 4);
    }
    for (int i = 0; i < 7; ++i)
        status.applied_pose[i] = applied[i];
    status.applied_fov = fov;
    confetti::Camera confetti_camera{
        {xyz[0], xyz[1], xyz[2]}, {angles[0], angles[1], angles[2]}, float(fov)};
    // A free (unattached) authored camera hands the lens its exact path motion; an
    // attach segment leaves the lens to measure the rendered pose delta.
    AuthoredMotion authored{};
    const bool attached = attach_segment && (attach_segment->flags & 1);
    const bool motion_known = c.mode == std::uint32_t(Mode::Play) && !attached &&
                              authored_motion(*command->path, phase, free_pose, authored);
    publish_weather_clock(demo, confetti_camera,
                          c.mode == std::uint32_t(Mode::Play) ? phase : -1.0, stage_command,
                          motion_known ? &authored : nullptr);
    const WeatherFrameClock particles = weather_frame_clock(
        demo, stage_command, c.mode == std::uint32_t(Mode::Play) ? phase : -1.0);
    confetti::on_frame(particles.time, particles.playing, particles.seeking, &confetti_camera,
                       confetti_enabled, confetti_height, confetti_despawn, confetti_preset,
                       confetti_intensity);
    if (c.mode == std::uint32_t(Mode::Play)) {
        // The final camera: attach targets, smoothing and blends included.
        const video::CameraSample rendered{{applied[0], applied[1], applied[2]},
                                           {applied[3], applied[4], applied[5]},
                                           fov};
        video::publish_path_replay_time(true, phase, completed, &rendered);
        player_capture::publish_replay_time(phase, completed);
    }
    finish(completed ? State::Completed
                     : (c.mode == std::uint32_t(Mode::Play) ? State::Playing : State::Armed),
           0,
           completed ? "Native path finished; holding the final camera for handoff."
                     : (c.mode == std::uint32_t(Mode::Play)
                            ? "Native path evaluates during each main-view setup."
                            : "Native camera held; waiting for playback or handoff."));
}
__declspec(noinline) static void __fastcall setup_hook(void* self, std::uintptr_t opaque) {
#if defined(_MSC_VER)
    auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
#else
    auto caller = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
#endif
    gOriginalSetup(self, opaque);
    on_view(self, caller);
}
// The fixed header checks for one control snapshot. Payload checks follow
// in admit_control.
static bool validate_control(const ControlHeader& c, DWORD editor_pid) noexcept {
    const auto height = (c.flags >> kConfettiHeightShift) & kConfettiHeightMask;
    const auto preset = (c.flags >> kParticlePresetShift) & kParticlePresetMask;
    return c.editor_pid == editor_pid && c.game_pid == GetCurrentProcessId() && c.mode <= 4 &&
           !(c.flags & ~(kFrozen | kAspect | kNoSeekRelief | kGamePov | kConfettiControlMask)) &&
           !((c.flags & kGamePov) &&
             ((c.flags & (kFrozen | kAspect)) || c.mode == std::uint32_t(Mode::Manual))) &&
           !((c.flags & kConfetti) &&
             (height < 100 || height > 1500 || preset >= confetti::kPresetCount)) &&
           std::isfinite(c.start_phase) && c.start_phase >= 0 && std::isfinite(c.speed) &&
           c.speed >= .05 && c.speed <= 4 && std::memchr(c.demo_name, 0, sizeof(c.demo_name));
}
// Admit one coherent control snapshot on the worker. Returns zero once a new
// command or a flags refresh is published, otherwise the refusal code
// (31 header, 32 payload, 33 start). A refusal leaves gCommand untouched.
static unsigned admit_control(const ControlHeader& control,
                              const std::vector<unsigned char>& payload, DWORD editor_pid,
                              std::shared_ptr<const NativeShot>& shot, std::uint32_t& accepted,
                              bool& manual) {
    if (!validate_control(control, editor_pid))
        return 31;
    gReliefAllowed.store(!(control.flags & kNoSeekRelief), std::memory_order_relaxed);
    if (control.command == accepted) {
        auto current = std::atomic_load(&gCommand);
        if (current) {
            auto refreshed = std::make_shared<Command>(*current);
            refreshed->wire.flags = control.flags;
            std::atomic_store(&gCommand, std::shared_ptr<const Command>(refreshed));
        }
        return 0;
    }
    auto candidate = shot;
    bool next_manual = control.mode == std::uint32_t(Mode::Manual) ||
                       (manual && control.mode == std::uint32_t(Mode::HoldCurrent));
    CameraPose seed{};
    bool has_seed = false;
    if (control.mode == std::uint32_t(Mode::Manual)) {
        if (control.payload_bytes) {
            if (control.payload_bytes != sizeof(seed))
                return 32;
            std::memcpy(seed.data(), payload.data(), sizeof(seed));
            if (!pose_valid(seed))
                return 32;
            has_seed = true;
        }
    } else if (control.payload_bytes) {
        auto parsed = std::make_shared<NativeShot>();
        std::string error;
        if (!parsed->load(payload.data(), payload.size(), error))
            return 32;
        candidate = parsed;
        next_manual = false;
    }
    if (control.mode && !next_manual &&
        (!candidate || control.start_phase > candidate->camera.duration()))
        return 33;
    std::vector<std::shared_ptr<const attach_runtime::Cache>> attach_caches;
    if ((control.flags & kGamePov) && candidate &&
        (!candidate->effects.empty() ||
         std::any_of(candidate->attach.segments().begin(),
                     candidate->attach.segments().end(),
                     [](const auto& segment) { return (segment.flags & 1) != 0; })))
        return 32;
    if (candidate)
        for (const auto& attach_segment : candidate->attach.segments()) {
            if (!(attach_segment.flags & 1)) {
                attach_caches.push_back(nullptr);
                continue;
            }
            // A shot may cut between players or bones. Resolve each distinct
            // source on the worker, never reuse the first source blindly.
            std::shared_ptr<const attach_runtime::Cache> reused;
            for (std::size_t index = 0; index < attach_caches.size(); ++index) {
                const auto& previous = candidate->attach.segments()[index];
                if (attach_caches[index] &&
                    previous.target.handle == attach_segment.target.handle &&
                    previous.target.entity_id == attach_segment.target.entity_id &&
                    previous.target.model == attach_segment.target.model &&
                    previous.point == attach_segment.point &&
                    previous.bone_hash == attach_segment.bone_hash) {
                    reused = attach_caches[index];
                    break;
                }
            }
            if (reused) {
                attach_caches.push_back(reused);
                continue;
            }
            auto attach_cache = std::make_shared<attach_runtime::Cache>();
            EditorAttachConfig attach_config{};
            if (!editor_attach_config(attach_config)) {
                attach_cache->error =
                    "Attach camera offsets are not available yet; reconnect "
                    "the editor session or re-play the shot.";
            } else {
                const char* attach_error = nullptr;
                attach_runtime::resolve(reinterpret_cast<HMODULE>(gClient),
                                        attach_runtime::offsets_from(attach_config),
                                        attach_segment.target, attach_segment,
                                        *attach_cache, attach_error);
                if (!attach_cache->ready && attach_error)
                    attach_cache->error = attach_error;
            }
            attach_caches.push_back(attach_cache);
        }
    auto command = std::make_shared<Command>();
    command->wire = control;
    command->shot = candidate;
    command->attach = std::move(attach_caches);
    command->manual = next_manual;
    command->has_manual_pose = has_seed;
    command->manual_pose = seed;
    manual = next_manual;
    if (candidate)
        command->path =
            std::shared_ptr<const NativePath>(candidate, &candidate->camera);
    shot = candidate;
    accepted = control.command;
    std::atomic_store_explicit(&gCommand, std::shared_ptr<const Command>(command),
                               std::memory_order_release);
    return 0;
}
// Both worker exits hand everything back: relief cvars, editor input and
// cursor, the viewer and media mappings, and any running recording.
// Inputs for the live replay stream gate, read on the worker thread.
static void replay_stream_inputs(dolly::replay_stream::win::PollInputs& in, DemoState& state) noexcept {
    in.profile = gReplayStreamProfile;
    in.engine = gEngine;
    in.read = &read_memory;
    std::uintptr_t demo = 0, table = 0;
    if (!gEngine || !read_value(gEngine + gEngineLayout.demo_global, demo) ||
        !read_value(demo, table) || table != gEngine + gEngineLayout.demo_table)
        return;
    in.player = demo;
    // The swap gate and teardown need the engine's own player state and the stub's name.
    if (!read_demo(state, false))
        return;
    in.playing = state.playing;
    in.paused = state.paused;
    in.demo_name = state.name;
    in.demo_tick = state.tick;
}
static void replay_stream_poll() noexcept {
    if (!dolly::replay_stream::win::interested())
        return;
    dolly::replay_stream::win::PollInputs in;
    DemoState state;
    replay_stream_inputs(in, state);
    dolly::replay_stream::win::poll(in);
}
static void replay_stream_release() noexcept {
    dolly::replay_stream::win::PollInputs in;
    DemoState state;
    replay_stream_inputs(in, state);
    dolly::replay_stream::win::release(in.player, in.playing && in.paused);
}
static HANDLE gDenseAnimMapping = nullptr;
static const unsigned char* gDenseAnimMemory = nullptr;
static std::size_t gDenseAnimMappedBytes = 0;
static std::uint32_t gDenseAnimSequence = 0;
static bool gDenseAnimHaveSeq = false;
static ULONGLONG gDenseAnimNextProbe = 0;

static void dense_anim_close_mapping() noexcept {
    if (gDenseAnimMemory) {
        UnmapViewOfFile(gDenseAnimMemory);
        gDenseAnimMemory = nullptr;
    }
    if (gDenseAnimMapping) {
        CloseHandle(gDenseAnimMapping);
        gDenseAnimMapping = nullptr;
    }
    gDenseAnimMappedBytes = 0;
    gDenseAnimSequence = 0;
    gDenseAnimHaveSeq = false;
}

static void dense_anim_worker_tick(const wchar_t* base_mapping, bool connected) noexcept {
    if (!connected || !base_mapping || !*base_mapping) {
        dense_anim_close_mapping();
        gDenseAnimNextProbe = 0;
        editor_set_dense_anim_snapshot_for_test({});
        return;
    }
    if (!gDenseAnimMemory) {
        const ULONGLONG now = GetTickCount64();
        if (now < gDenseAnimNextProbe)
            return;
        gDenseAnimNextProbe = now + 250;
        try {
            std::wstring dense_name(base_mapping);
            dense_name += L".dense_anim";
            HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, dense_name.c_str());
            if (!h)
                return;
            const auto* mem = static_cast<const unsigned char*>(
                MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0));
            if (!mem) {
                CloseHandle(h);
                return;
            }
            MEMORY_BASIC_INFORMATION mbi{};
            const std::size_t mapped =
                VirtualQuery(mem, &mbi, sizeof(mbi))
                    ? std::min<std::size_t>(mbi.RegionSize, dense_anim::kMaxMappingBytes)
                    : 0;
            if (mapped < sizeof(dense_anim::WireHeader)) {
                UnmapViewOfFile(mem);
                CloseHandle(h);
                return;
            }
            gDenseAnimMapping = h;
            gDenseAnimMemory = mem;
            gDenseAnimMappedBytes = mapped;
            gDenseAnimHaveSeq = false;
            gDenseAnimSequence = 0;
        } catch (...) {
            dense_anim_close_mapping();
            return;
        }
    }
    auto read_seq = []() noexcept -> std::uint32_t {
        const auto v = *reinterpret_cast<const volatile LONG*>(gDenseAnimMemory + 8);
        MemoryBarrier();
        return static_cast<std::uint32_t>(v);
    };
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        const std::uint32_t seq0 = read_seq();
        if (!seq0 || (seq0 & 1u))
            return;
        if (gDenseAnimHaveSeq && seq0 == gDenseAnimSequence)
            return;
        dense_anim::WireHeader hdr{};
        std::memcpy(&hdr, gDenseAnimMemory, sizeof(hdr));
        MemoryBarrier();
        if (read_seq() != seq0 || hdr.sequence != seq0)
            continue;
        bool magic_zero = true;
        for (char c : hdr.magic) {
            if (c != '\0') {
                magic_zero = false;
                break;
            }
        }
        if (magic_zero) {
            editor_set_dense_anim_snapshot_for_test({});
            dense_anim_close_mapping();
            gDenseAnimNextProbe = GetTickCount64() + 250;
            return;
        }
        if (std::memcmp(hdr.magic, dense_anim::kWireMagic, sizeof(dense_anim::kWireMagic)) != 0 ||
            hdr.abi != dense_anim::kWireAbi || hdr.total_bytes < sizeof(dense_anim::WireHeader) ||
            hdr.total_bytes > dense_anim::kMaxMappingBytes) {
            gDenseAnimSequence = seq0;
            gDenseAnimHaveSeq = true;
            return;
        }
        if (hdr.total_bytes > gDenseAnimMappedBytes) {
            dense_anim_close_mapping();
            gDenseAnimNextProbe = 0;
            return;
        }
        try {
            std::vector<unsigned char> buf(hdr.total_bytes);
            std::memcpy(buf.data(), gDenseAnimMemory, hdr.total_bytes);
            MemoryBarrier();
            if (read_seq() != seq0 || std::memcmp(buf.data(), &hdr, sizeof(hdr)) != 0)
                continue;
            auto bundle = std::make_shared<dense_anim::DenseBundle>();
            if (dense_anim::decode(buf.data(), buf.size(), *bundle)) {
                editor_set_dense_anim_snapshot_for_test(
                    std::shared_ptr<const dense_anim::DenseBundle>(std::move(bundle)));
            }
            gDenseAnimSequence = seq0;
            gDenseAnimHaveSeq = true;
            return;
        } catch (...) {
            return;
        }
    }
}

static void release_worker_session() noexcept {
    cancel_replay_lift_session();
    cancel_live_take_session();
    replay_stream_release();
    player_capture::set_stage_hidden_handle(0);
    seek_relief_release();
    gLowFpsRagdollGuard.restore();
    panorama_clock::reset_for_session_end();
    reset_replay_team_colors();
    dense_anim_worker_tick(nullptr, false);
    pov_smooth::worker_tick(nullptr, false);
    map_edit_runtime::set_hero_owner_handles(nullptr, 0);
    editor_worker_tick(gMemory, false);
    visualization_worker_tick(nullptr, false);
    media_worker_tick(nullptr, false);
    // Delete every sandbox object on the game thread, release model references
    // and remove the world-teardown hook before the session ends.
    stage_fx_runtime::disable();
    scene_sandbox_runtime::shutdown();
    custom_mesh_dx11::shutdown_workers();
    video::shutdown();
    movie_audio_shutdown();
}
static DWORD WINAPI worker(void*) {
    try {
        std::wstring mapping;
        DWORD editor_pid = 0;
        if (!read_config(mapping, editor_pid))
            return 0;
        gMapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapping.c_str());
        if (!gMapping)
            return 0;
        gMemory = static_cast<unsigned char*>(
            MapViewOfFile(gMapping, FILE_MAP_ALL_ACCESS, 0, 0, kMappingBytes));
        if (!gMemory)
            return 0;
        gEditor = OpenProcess(SYNCHRONIZE, FALSE, editor_pid);
        if (!gEditor) {
            startup_status(State::Fault, 20, "Could not verify the Dolly editor process.");
            return 0;
        }
        clear_stale_capture_ipc_files();
        // The engine can create character shaders while this worker waits for
        // client modules and verifies their images. Those COM resources cannot
        // be reconstructed from later input layouts. Collect exact creation
        // metadata now, without enabling any producer/draw/camera ownership.
        // Failure remains optional: normal overlay discovery retries later.
        player_capture::prime_creation_metadata();
        startup_status(State::Starting, 0, "Waiting for Deadlock client and engine modules.");
        // Published build definitions, cached beside this DLL by the editor.
        // A missing or malformed file simply leaves the bundled table active.
        load_remote_definitions();
        double began = now_seconds();
        HMODULE client = nullptr, engine = nullptr;
        while (now_seconds() - began < 120 && WaitForSingleObject(gEditor, 0) == WAIT_TIMEOUT) {
            client = GetModuleHandleW(L"client.dll");
            engine = GetModuleHandleW(L"engine2.dll");
            if (client && engine)
                break;
            Sleep(20);
        }
        if (!resolve_engine_layout(engine, gEngineLayout)) {
            startup_status(
                State::Unsupported, 21,
                "The installed engine2.dll does not match this native build. Use Console camera and provide the updated DLL.");
            return 0;
        }
        gClient = reinterpret_cast<std::uintptr_t>(client);
        gEngine = reinterpret_cast<std::uintptr_t>(engine);
        // The live replay stream swap is admitted only on an engine2.dll whose
        // engine.replay_stream block was reviewed; published definitions cannot add one.
        for (const auto& profile : dolly::replay_stream::kEngineProfiles)
            if (module_matches(engine, profile.sha256, profile.image_size))
                gReplayStreamProfile = &profile;
        gCompat = resolve_client_profile(client, true, &gRemoteDefinitions);
        if (!gCompat.resolved) {
            startup_status(
                State::Unsupported, 21,
                "Installed game modules do not match this native build. Use Console camera and provide updated DLLs.");
            return 0;
        }
        attach_runtime::configure_client(client);
        confetti::initialize(gClient);
        player_capture::set_particle_effect_snapshot(
            [](player_capture::ActiveParticleEffect* out, std::size_t max_out,
               std::uintptr_t* particles_base, std::uintptr_t* particles_size) noexcept -> std::size_t {
                if (!out || max_out == 0)
                    return 0;
                constexpr std::size_t kBatch = 512;
                const std::size_t limit = max_out < kBatch ? max_out : kBatch;
                confetti::ActiveEffect tmp[kBatch];
                const std::size_t n =
                    confetti::api_snapshot_active_effects(tmp, limit, particles_base, particles_size);
                for (std::size_t i = 0; i < n; ++i)
                    out[i] = {tmp[i].effect, tmp[i].collection};
                return n;
            });
        player_capture::set_entity_handle_resolver(&attach_runtime::resolve_entity_handle);
        // Scene sandbox: fail-closed on the reviewed build-6883 modules. The
        // first call may run before meshsystem.dll is resident; the worker
        // retries while a module is merely missing.
        scene_sandbox_runtime::initialize(gClient);
        if (!init_cvar_interface()) {
            startup_status(
                State::Unsupported, 26,
                "The tier0 cvar interface does not match this native build. Use Console camera mode.");
            return 0;
        }
        dolly::map_edit_runtime::set_cvar_resolver(&native_find_cvar_data_by_name);
        run_native_cvar_unhide_sweep(gMemory, 0);
        gCameraCache = camera_view::resolve(
            client, gClient + gCompat.setup, gCompat.camera_layout_revision,
            gCompat.view_setup_delegate ? gClient + gCompat.view_setup_delegate : 0);
        if (!gCameraCache.basis) {
            startup_status(
                State::Unsupported, 37,
                "The native camera visibility layout differs from this Dolly build. Use Console camera mode.");
            return 0;
        }
        unsigned char prologue[sizeof(kSetupPrologue)]{};
        if (!read_memory(gClient + gCompat.setup, prologue, sizeof(prologue)) ||
            std::memcmp(prologue, gCompat.setup_prologue, sizeof(prologue))) {
            startup_status(State::Unsupported, 22,
                           "Native view function bytes differ; no hook was installed.");
            return 0;
        }
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(&setup_hook), &pinned)) {
            startup_status(State::Fault, 25,
                           "Could not keep the native callback resident; no hook was installed.");
            return 0;
        }
        const auto hook_init = MH_Initialize();
        if ((hook_init != MH_OK && hook_init != MH_ERROR_ALREADY_INITIALIZED) ||
            MH_CreateHook(reinterpret_cast<void*>(gClient + gCompat.setup),
                          reinterpret_cast<void*>(setup_hook),
                          reinterpret_cast<void**>(&gOriginalSetup)) != MH_OK) {
            startup_status(State::Fault, 23, "Could not prepare the native view hook.");
            return 0;
        }
        if (!install_minimap_guard(client)) {
            startup_status(State::Unsupported, 48,
                           "The replay minimap guard could not be verified; restart with a compatible Dolly build.");
            return 0;
        }
        install_clock_drift_guard(engine);
        install_match_clock_guard(client);
        // Follow owns its reviewed correction independently of the core camera.
        // Failed/partially installed callbacks remain resident pass-through;
        // the editor must refuse Follow before any rig/target writes.
        try {
            gCapabilities.at(Capability::FollowAnchor) = install_follow_anchor(client);
        } catch (...) {
            gCapabilities.at(Capability::FollowAnchor) = {
                CapabilityState::Unavailable, CapabilityReason::InitializationException};
        }
        install_replay_team_colors(client);
        // Collect shader metadata during hideout/replay loading, not only after
        // the first camera command (when character shaders may already exist).
        // Keep disk hashing off the render callback and retain the exact gate.
        gCapabilities.at(Capability::CameraEffects) = install_gameplay_effect_filter(client);
        if (!usable(gCapabilities.at(Capability::CameraEffects))) {
            startup_status(
                State::Unsupported, 47,
                "The selected-player effect filter could not be verified; no camera ownership was enabled.");
            return 0;
        }
        const auto scene_module = GetModuleHandleW(L"scenesystem.dll");
        // Select the entire reviewed layout/ABI from the exact scene/renderer
        // pair. A new module cannot inherit an older producer through booleans.
        const auto renderer_module = GetModuleHandleW(L"rendersystemdx11.dll");
        const auto scene_hash = scene_module ? hash_file(module_path(scene_module)) : std::string{};
        const auto renderer_hash =
            renderer_module ? hash_file(module_path(renderer_module)) : std::string{};
        const auto* scene_profile = player_capture::reviewed_scene_profile(
            scene_hash.c_str(), module_image_size(scene_module), renderer_hash.c_str(),
            module_image_size(renderer_module));
        player_capture::configure(reinterpret_cast<std::uintptr_t>(scene_module),
                                  scene_profile);
        // Install the reviewed producer hook immediately if an observer (such as
        // the Scene sandbox world capture) already requested it, so desktop-driven
        // edits work even before the in-game F8 overlay is opened.
        if (player_capture::producer_hook_requested())
            player_capture::install_producer_hook();
        gHeartbeatTime = now_seconds();
        HeartbeatMonitor heartbeat_monitor(gMemory, gEditor);
        if (MH_EnableHook(reinterpret_cast<void*>(gClient + gCompat.setup)) != MH_OK) {
            startup_status(State::Fault, 24, "Could not enable the native view hook.");
            return 0;
        }
        gHookInstalled = true;
        gCapabilities.at(Capability::CameraCore) = {CapabilityState::Ready, CapabilityReason::None};
        publish_native_capabilities();
        // Hook discovery and installation happen on the worker, never in DllMain
        // or the view callback. The main camera remains usable if overlay fails.
        editor_install_input_hooks();
        install_overlay_hooks();
        auto sound = GetModuleHandleW(L"soundsystem.dll");
        sound_capture_install(sound, exact_sound_profile(sound));
        // The movie-WAV owner, virtual methods and host_framerate registration
        // are reviewed for these exact engines. The hook only changes the movie
        // clock while host_framerate is positive; real-time recording is unchanged.
        const auto install_movie_audio = [engine](HMODULE sound_module) {
            if (!gReviewedMovieAudioEngine)
                return;
            movie_audio_install(engine, sound_module,
                (module_matches(engine, kBuild6801EngineHash, 0x906000) &&
                 module_matches(sound_module, kSound6801Hash, 0x6bf000)) ||
                (module_matches(engine, kBuild6853EngineHash, 0x906000) &&
                 module_matches(sound_module, kSound6853Hash, 0x6c1000)) ||
                (module_matches(engine, kBuild6861EngineHash, 0x905000) &&
                 module_matches(sound_module, kSound6861Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6864EngineHash, 0x905000) &&
                 module_matches(sound_module, kSound6864Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6866EngineHash, 0x906000) &&
                 module_matches(sound_module, kSound6866Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6897EngineHash, 0x906000) &&
                 module_matches(sound_module, kSound6897Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6899EngineHash, 0x906000) &&
                 module_matches(sound_module, kSound6899Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6905EngineHash, 0x907000) &&
                 module_matches(sound_module, kSound6905Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6912EngineHash, 0x907000) &&
                 module_matches(sound_module, kSound6905Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6913EngineHash, 0x907000) &&
                 module_matches(sound_module, kSound6905Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6915EngineHash, 0x907000) &&
                 module_matches(sound_module, kSound6905Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6938EngineHash, 0x907000) &&
                 module_matches(sound_module, kSound6905Hash, 0x6c0000)) ||
                (module_matches(engine, kBuild6942EngineHash, 0x907000) &&
                 module_matches(sound_module, kSound6942Hash, 0x6c1000)),
                module_matches(engine, kBuild6853EngineHash, 0x906000),
                module_matches(engine, kBuild6861EngineHash, 0x905000),
                module_matches(engine, kBuild6864EngineHash, 0x905000),
                module_matches(engine, kBuild6866EngineHash, 0x906000) ||
                module_matches(engine, kBuild6897EngineHash, 0x906000) ||
                module_matches(engine, kBuild6899EngineHash, 0x906000),
                module_matches(engine, kBuild6905EngineHash, 0x907000),
                module_matches(engine, kBuild6912EngineHash, 0x907000),
                module_matches(engine, kBuild6913EngineHash, 0x907000),
                module_matches(engine, kBuild6915EngineHash, 0x907000),
                module_matches(engine, kBuild6938EngineHash, 0x907000) ||
                module_matches(engine, kBuild6942EngineHash, 0x907000));
        };
        install_movie_audio(sound);
        // Hook and original trampoline remain resident until process exit. Losing
        // the editor only releases ownership, avoiding code-unload races in a view.
        std::shared_ptr<const NativeShot> shot;
        std::uint32_t accepted = 0;
        bool manual = false;
        std::vector<unsigned char> payload;
        HMODULE diagnostic_renderer = nullptr;
        ULONGLONG next_renderer_probe = 0;
        ULONGLONG next_sound_probe = 0;
        unsigned sound_attempts = 0;
        ControlRejection rejection;
        for (;;) {
            minimap_guard_diagnostics();
            publish_follow_anchor(gMemory);
            poll_native_cvar_unhide_request(gMemory);
            if (WaitForSingleObject(gEditor, 0) != WAIT_TIMEOUT) {
                gWorkerError = 30;
                release_worker_session();
                break;
            }
            const bool editor_alive = now_seconds() - gHeartbeatTime.load() < 2.0;
            dense_anim_worker_tick(mapping.c_str(), editor_alive);
            pov_smooth::worker_tick(mapping.c_str(), editor_alive);
            editor_worker_tick(gMemory, editor_alive);
            visualization_worker_tick(mapping.c_str(), editor_alive);
            media_worker_tick(mapping.c_str(), editor_alive);
            const auto diagnostic_now = GetTickCount64();
            // Scene sandbox modules can appear after the first probe; retry
            // cheaply while one is missing. A reviewed-build mismatch is final.
            static ULONGLONG next_sandbox_probe = 0;
            if (!scene_sandbox_runtime::available() && diagnostic_now >= next_sandbox_probe) {
                next_sandbox_probe = diagnostic_now + 2000;
                scene_sandbox_runtime::initialize(gClient);
            }
            if (!sound_capture_available() && sound_attempts < 8 &&
                diagnostic_now >= next_sound_probe) {
                next_sound_probe = diagnostic_now + 2000;
                ++sound_attempts;
                const auto module = GetModuleHandleW(L"soundsystem.dll");
                if (module) {
                    // The fixed-step sample map was skipped if the module was
                    // not loaded at startup; add it now.
                    if (!sound)
                        install_movie_audio(module);
                    sound = module;
                    sound_capture_install(module, exact_sound_profile(module));
                }
            }
            if (diagnostic_now >= next_renderer_probe) {
                next_renderer_probe = diagnostic_now + 1000;
                const auto module = GetModuleHandleW(L"rendersystemdx11.dll");
                if (module != diagnostic_renderer) {
                    diagnostic_renderer = module;
                    // Optional observation only. Fingerprint failures must never stop the
                    // camera worker, alter ownership, or write into the game renderer.
                    try {
                        const auto hash = module ? hash_file(module_path(module)) : std::string();
                        renderer_diagnostics_probe(reinterpret_cast<std::uintptr_t>(module),
                                                   hash.c_str());
                    } catch (...) {
                        renderer_diagnostics_probe(reinterpret_cast<std::uintptr_t>(module), "");
                    }
                }
            }
            renderer_diagnostics_tick(gMemory);
            // Apply the reversible render relief while a replay is seeking
            // (the main cause of the vertex-buffer overflow and lingering
            // effects) or the engine's buffer queue is already near capacity.
            // Stage sessions never seek a replay, so skip relief there.
            seek_relief_tick(
                !editor_stage_mode() &&
                gReliefAllowed.load(std::memory_order_relaxed) &&
                (gDemoSeeking.load(std::memory_order_relaxed) || overlay_renderer_pressure()));
            ControlHeader control{};
            if (read_control(control, payload, accepted, rejection)) {
                // CreateProcess can reach the proxy before the launcher receives the PID.
                if (control.game_pid == 0) {
                    Sleep(5);
                    continue;
                }
                // A refusal keeps the acknowledged command running; the editor
                // sees its new command go unacknowledged.
                const auto refused =
                    admit_control(control, payload, editor_pid, shot, accepted, manual);
                rejection = refused ? ControlRejection{control.sequence, control.command, refused}
                                    : ControlRejection{};
            }
            static double last_roster_publish = 0;
            const double roster_now = now_seconds();
            const bool urgent_roster =
                gRosterRefreshRequested.exchange(false, std::memory_order_acq_rel) &&
                (roster_now - last_roster_publish >= 0.25);
            if (gMemory && (urgent_roster || roster_now - last_roster_publish >= 2.0)) {
                last_roster_publish = roster_now;
                auto heroes = std::make_shared<attach_runtime::HeroNodes>();
                attach_runtime::publish_roster(gMemory, reinterpret_cast<HMODULE>(gClient),
                                               heroes.get());
                std::uint32_t hero_handles[map_edit_runtime::kMaxExcludedOwners]{};
                std::size_t hero_handle_count = 0;
                for (std::uint32_t hi = 0;
                     hi < heroes->count && hero_handle_count < map_edit_runtime::kMaxExcludedOwners;
                     ++hi) {
                    if (heroes->heroes[hi].handle)
                        hero_handles[hero_handle_count++] = heroes->heroes[hi].handle;
                }
                map_edit_runtime::set_hero_owner_handles(hero_handles, hero_handle_count);
                std::atomic_store(&gHeroNodes,
                                  std::shared_ptr<const attach_runtime::HeroNodes>(heroes));
            }
            static double last_lamp_scan = 0.0;
            const auto map_edit_cfg = editor_map_edit_snapshot();
            const double lamp_cadence = (map_edit_cfg && map_edit_cfg->lamp_pick_mode) ? 0.5 : 2.0;
            if (gMemory && roster_now - last_lamp_scan >= lamp_cadence) {
                last_lamp_scan = roster_now;
                EditorAttachConfig lamp_cfg{};
                if (editor_attach_config(lamp_cfg)) {
                    std::uintptr_t entity_system = 0;
                    if (attach_runtime::locate_entity_system(reinterpret_cast<HMODULE>(gClient),
                                                             entity_system)) {
                        const auto lamp_offsets = attach_runtime::offsets_from(lamp_cfg);
                        const auto sb_status = scene_sandbox_runtime::status();
                        void* active_world = reinterpret_cast<void*>(
                            static_cast<std::uintptr_t>(sb_status.world_ptr));
                        std::vector<attach_runtime::MapLampEntity> lamps;
                        if (active_world && attach_runtime::walk_map_lamp_entities(
                                entity_system, lamp_offsets, active_world, lamps,
                                map_edit_runtime::kMaxObservedLamps)) {
                            for (const auto& lamp : lamps) {
                                // Only register entities bound to a live CSceneObject light;
                                // baked-only static lights have no runtime scene light object.
                                if (!lamp.scene_light_obj)
                                    continue;
                                map_edit_runtime::observe_lamp_entity(
                                    lamp.instance, lamp.pos, lamp.radius, lamp.scene_light_obj,
                                    active_world, 0);
                            }
                        }
                    }
                }
            }
            poll_replay_lift_worker(reinterpret_cast<HMODULE>(gClient), roster_now);
            poll_live_take_worker(reinterpret_cast<HMODULE>(gClient), roster_now);
            // Resolve the selected attach target whenever the editor publishes
            // a different selection; used by both preview and snap.
            static std::uint32_t attach_preview_sequence = 0;
            static std::uint32_t attach_preview_command = 0;
            EditorAttachConfig attach_config{};
            if (editor_attach_config(attach_config)) {
                if ((attach_config.flags & 3) == 3) {
                    const auto active_camera = std::atomic_load(&gCommand);
                    const auto camera_command = active_camera ? active_camera->wire.command : 0;
                    if (attach_config.sequence != attach_preview_sequence ||
                        camera_command != attach_preview_command) {
                        attach_preview_sequence = attach_config.sequence;
                        attach_preview_command = camera_command;
                        auto preview = std::make_shared<AttachPreview>();
                        preview->sequence = attach_config.sequence;
                        preview->camera_command = camera_command;
                        preview->schema = attach_runtime::offsets_from(attach_config);
                        for (int index = 0; index < 6; ++index)
                            preview->authored[index] = attach_config.offset[index];
                        preview->point = static_cast<AttachPoint>(attach_config.point);
                        preview->smoothing = attach_config.smoothing;
                        preview->handle = attach_config.handle;
                        preview->entity_index = attach_config.entity_id;
                        preview->model = attach_config.model;
                        preview->bone_hash = attach_config.bone_hash;
                        AttachTarget target;
                        target.handle = attach_config.handle;
                        target.entity_id = attach_config.entity_id;
                        target.model = attach_config.model;
                        const char* attach_error = nullptr;
                        AttachSegment preview_segment{};
                        const bool collecting_picker = (attach_config.flags & 8) != 0;
                        preview_segment.point =
                            collecting_picker ? AttachPoint::eyes : preview->point;
                        preview_segment.bone_hash = attach_config.bone_hash;
                        auto previous = std::atomic_load(&gAttachPreview);
                        AttachSample check{};
                        const bool reuse =
                            !collecting_picker && previous && previous->cache.ready &&
                            previous->handle == preview->handle &&
                            previous->entity_index == preview->entity_index &&
                            previous->model == preview->model &&
                            previous->point == preview->point &&
                            previous->bone_hash == preview->bone_hash &&
                            previous->cache.resolution.matches(preview_segment) &&
                            attach_runtime::sample(preview->schema, previous->cache,
                                                   preview_segment, check, attach_error);
                        if (reuse)
                            preview->cache = previous->cache;
                        else
                            attach_runtime::resolve(
                                reinterpret_cast<HMODULE>(gClient), preview->schema, target,
                                preview_segment, preview->cache, attach_error, collecting_picker);
                        if (collecting_picker && preview->cache.ready &&
                            (preview->cache.handle != attach_config.handle ||
                             preview->cache.entity_index != attach_config.entity_id ||
                             preview->cache.model != attach_config.model)) {
                            preview->cache.ready = false;
                            attach_error = "The selected player changed. Reopen Bone Picker.";
                        }
                        if (collecting_picker) {
                            if (!preview->cache.picker)
                                preview->cache.picker = std::make_shared<PickerCatalog>();
                            preview->cache.picker->sequence = attach_config.sequence;
                            // Carry the resolver error (if any) so an empty catalog
                            // can explain itself in the picker instead of showing
                            // an unexplained empty bone list.
                            preview->cache.picker->error[0] = 0;
                            const char* picker_failure =
                                !preview->cache.ready ? attach_error : nullptr;
                            if (picker_failure)
                                std::snprintf(preview->cache.picker->error,
                                              sizeof(preview->cache.picker->error), "%s",
                                              picker_failure);
                            picker_publish(preview->cache.picker);
                        }
                        if (!preview->cache.ready && attach_error)
                            preview->cache.error = attach_error;
                        if (!reuse)
                            attach_runtime::publish_bones(gMemory, &preview->cache);
                        std::atomic_store_explicit(&gAttachPreview,
                                                   std::shared_ptr<const AttachPreview>(preview),
                                                   std::memory_order_release);
                    }
                } else if (attach_preview_sequence) {
                    attach_preview_sequence = 0;
                    attach_preview_command = 0;
                    attach_runtime::publish_bones(gMemory, nullptr);
                    std::atomic_store_explicit(&gAttachPreview,
                                               std::shared_ptr<const AttachPreview>(),
                                               std::memory_order_release);
                }
            }
            publish_picker_result();
            replay_stream_poll();
            Sleep(5);
        }
    } catch (...) {
        release_worker_session();
        gWorkerError = 99;
        if (!gHookInstalled)
            startup_status(
                State::Fault, 99,
                "Native bridge initialization failed; console unlocker remains available.");
    }
    return 0;
}
static BOOL CALLBACK start_worker(PINIT_ONCE, PVOID, PVOID*) {
    if (!pin_worker_module(reinterpret_cast<const void*>(&worker))) {
        OutputDebugStringA("Dolly native: could not keep startup worker resident.\n");
        return FALSE;
    }
    HANDLE thread = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
    if (!thread)
        return FALSE;
    CloseHandle(thread);
    return TRUE;
}
// The game only says that the server interface is missing. Leave the stage and
// Windows error beside the module so the editor can name the real reason, for
// example a security policy that refuses the unsigned unlocker DLL.
static void report_unlocker(const char* stage, DWORD error) noexcept {
    try {
        FILE* file = nullptr;
        const auto path = beside_module(L"dolly_unlocker_load.txt");
        if (!path.empty() && !_wfopen_s(&file, path.c_str(), L"wb") && file) {
            std::fprintf(file, "DOLLY_UNLOCKER_LOAD_1\nstage %s\nerror %lu\n", stage,
                         static_cast<unsigned long>(error));
            std::fclose(file);
        }
    } catch (...) {
    }
}
static std::wstring resolve_real_game_server_dll() {
    const auto self = module_path(gModule);
    if (self.empty())
        return {};
    // Expected path: <game_dir>\citadel_dolly_<id>\cvar_unlocker\bin\win64\server.dll
    std::wstring cur = self;
    std::wstring overlay_dir;
    for (int step = 0; step < 5; ++step) {
        const auto slash = cur.find_last_of(L"\\/");
        if (slash == std::wstring::npos)
            return {};
        if (step == 4)
            overlay_dir = cur.substr(slash + 1);
        cur.resize(slash);
    }
    constexpr wchar_t kPrefix[] = L"citadel_dolly_";
    if (overlay_dir.size() <= (sizeof(kPrefix) / sizeof(wchar_t) - 1) ||
        _wcsnicmp(overlay_dir.c_str(), kPrefix, sizeof(kPrefix) / sizeof(wchar_t) - 1) != 0)
        return {};
    const std::wstring candidate = cur + L"\\citadel\\bin\\win64\\server.dll";
    if (_wcsicmp(candidate.c_str(), self.c_str()) == 0)
        return {};
    return candidate;
}

static BOOL CALLBACK load_unlocker(PINIT_ONCE, PVOID, PVOID*) {
    if (!development_flags()) {
        report_unlocker("flags", 0);
        return TRUE;
    }
    auto legacy_path = beside_module(L"dolly_cvar_unlocker.dll");
    const bool has_legacy =
        !legacy_path.empty() && GetFileAttributesW(legacy_path.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (has_legacy) {
        SetLastError(0);
        const auto hash = hash_file(legacy_path);
        if (hash != reviewed::Unlocker::SHA256) {
            // An unreadable file keeps the error from opening it; a changed one has none.
            report_unlocker(hash.empty() ? "read" : "hash", hash.empty() ? GetLastError() : 0);
            return TRUE;
        }
        HMODULE module =
            LoadLibraryExW(legacy_path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!module) {
            report_unlocker("load", GetLastError());
            return TRUE;
        }
        gOriginalFactory = reinterpret_cast<Factory>(GetProcAddress(module, "CreateInterface"));
        if (!gOriginalFactory) {
            report_unlocker("export", GetLastError());
            return TRUE;
        }
        gLegacyUnlockerLoaded.store(true, std::memory_order_release);
        return TRUE;
    }
    // Native direct-server mode: forward CreateInterface directly to Deadlock's
    // real server.dll and unhide ConVars/ConCommands natively inside DollyNative.dll.
    const auto real_server = resolve_real_game_server_dll();
    if (real_server.empty()) {
        report_unlocker("path", GetLastError());
        return TRUE;
    }
    SetLastError(0);
    HMODULE module = LoadLibraryExW(real_server.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) {
        report_unlocker("load", GetLastError());
        return TRUE;
    }
    gOriginalFactory = reinterpret_cast<Factory>(GetProcAddress(module, "CreateInterface"));
    if (!gOriginalFactory) {
        report_unlocker("export", GetLastError());
        return TRUE;
    }
    gDirectServerMode.store(true, std::memory_order_release);
    return TRUE;
}
}
extern "C" __declspec(dllexport) unsigned DollyNativeProtocolVersion() {
    return dolly::kBridgeAbi;
}
// Win64 implements these operations as intrinsics, so kernel32 need not export
// callable functions for ctypes. Expose our own stable C entry points instead.
// This shared-memory utility does not initialize the unlocker or camera hook.
extern "C" __declspec(dllexport) LONG DollyAtomicExchange32(volatile LONG* target, LONG value) {
    return InterlockedExchange(target, value);
}
extern "C" __declspec(dllexport) LONG64 DollyAtomicExchange64(volatile LONG64* target,
                                                              LONG64 value) {
    return InterlockedExchange64(target, value);
}
extern "C" __declspec(dllexport) LONG DollyAtomicCompareExchange32(volatile LONG* target,
                                                                   LONG value, LONG comparand) {
    return InterlockedCompareExchange(target, value, comparand);
}
extern "C" __declspec(dllexport) void* CreateInterface(const char* name, int* result) {
    try {
        InitOnceExecuteOnce(&gLoaderOnce, load_unlocker, nullptr, nullptr);
        if (!gOriginalFactory) {
            if (result)
                *result = 1;
            OutputDebugStringA(
                "Dolly native: development flags or verified cvar unlocker missing.\n");
            return nullptr;
        }
        void* original = gOriginalFactory(name, result);
        InitOnceExecuteOnce(&gWorkerOnce, start_worker, nullptr, nullptr);
        return original;
    } catch (...) {
        if (result)
            *result = 1;
        return nullptr;
    }
}
BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        gModule = module;
        QueryPerformanceFrequency(&gFrequency);
    } else if (reason == DLL_PROCESS_DETACH) {
        // No later view can use the interface; start the next load from the
        // legacy representation rather than a stale Season-2 selection.
        gCvarSeason2Types = false;
    }
    return TRUE;
}
