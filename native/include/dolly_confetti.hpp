#pragma once

#include <cstddef>
#include <cstdint>

namespace dolly::confetti {

// Protocol-stable preset ids: append only, never reorder. The Python registry
// mirrors this count and tests assert the two stay in step.
constexpr int kPresetCount = 8;

struct Camera {
    struct Vec3 {
        float x{}, y{}, z{};
    } origin{};
    struct Angles {
        float pitch{}, yaw{}, roll{};
    } angles{};
    float fov{90.0f};
};

// Bounded Dolly-side counters, published for diagnostics only. They prove
// whether Dolly created, reset or released an effect at a given moment; they
// carry no engine liveness or particle-state information.
struct Diagnostics {
    std::uint32_t state{};
    std::uint32_t handles{};
    std::uint32_t starts{}, start_failures{};
    std::uint32_t frames{}, running_frames{}, resets{};
    std::uint32_t stop_disabled{}, stop_reconfigured{}, stop_seek{}, stop_backward{};
    std::uint32_t stop_invalid{}, stop_shutdown{}, stop_create_failed{};
    std::uint32_t state_changes{};
    // Worst backward step seen from the published replay clock, in seconds.
    double max_backward_delta{};
};

// The particle entry points are enabled only for a fingerprinted client build.
bool initialize(std::uintptr_t client_base) noexcept;
void disable() noexcept;
void on_frame(double replay_time, bool replay_active, bool seeking, const Camera* camera,
              bool enabled, float spawn_height, bool despawn_on_ground,
              int preset, float intensity) noexcept;
const char* status() noexcept;
Diagnostics diagnostics() noexcept;

// Single-effect calls on the same fingerprinted particle entry points, for
// effects another owner (Stage FX) creates, moves and releases itself. Each
// takes the particle mutex; none touches the classic camera particles.
// Whether a supported client build was fingerprinted.
bool api_available() noexcept;
// Whether the engine's particle manager exists right now (a map is loaded).
bool api_manager_ready() noexcept;
// Opaque identity token for the current engine particle manager (0 when no
// supported client is fingerprinted or no map/manager is loaded). A change in
// non-zero token means a map reload swapped the manager and invalidated every
// handle created against the previous one.
std::uintptr_t api_manager_token() noexcept;
// One stock effect ("particles/....vpcf"); -1 when unavailable or refused.
int api_create(const char* vpcf_path) noexcept;
// Control point `cp` of `handle`; a no-op without a client or for handle < 0.
void api_set_control(int handle, int cp, const Camera::Vec3& value) noexcept;
// Control point 0 (origin and orientation) of `handle`.
void api_set_transform(int handle, const Camera::Vec3& origin,
                       const Camera::Angles& angles) noexcept;
// Destroy (`immediate` false lets live particles fade out / play their endcap)
// then release `handle`.
void api_destroy_and_release(int handle, bool immediate = true) noexcept;
// Whether paused-replay single-handle simulation resolved cleanly on this build.
bool api_paused_simulate_available() noexcept;
// Advance one live particle handle by `dt` seconds on the admitted game thread
// while a paused replay holds gpGlobals->frametime at zero. Returns true only
// when the handle was found and stepped through fingerprinted vtable entries.
bool api_simulate_paused(int handle, float dt) noexcept;

struct ActiveEffect {
    std::uintptr_t effect = 0;     // verified CNewParticleEffect*
    std::uintptr_t collection = 0; // verified root CParticleCollection*
};
// Read-only snapshot of live particle effects from CGameParticleManager for
// Players-layer attachment resolution (e.g. hanging soul bag / carried urn).
// Never mutates engine state or invokes effect/collection virtual methods.
std::size_t api_snapshot_active_effects(ActiveEffect* out, std::size_t max_out,
                                        std::uintptr_t* particles_base = nullptr,
                                        std::uintptr_t* particles_size = nullptr) noexcept;

} // namespace dolly::confetti
