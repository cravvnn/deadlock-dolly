#pragma once

#include <cstddef>
#include <cstdint>

namespace dolly::confetti {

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

struct Diagnostics {
    std::uint32_t state{};
    std::uint32_t handles{};
    std::uint32_t starts{}, start_failures{};
    std::uint32_t frames{}, running_frames{}, resets{};
    std::uint32_t stop_disabled{}, stop_reconfigured{}, stop_seek{}, stop_backward{};
    std::uint32_t stop_invalid{}, stop_shutdown{}, stop_create_failed{};
    std::uint32_t state_changes{};
    double max_backward_delta{};
};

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
bool api_manager_ready() noexcept;
std::uintptr_t api_manager_token() noexcept;
int api_create(const char* vpcf_path) noexcept;
void api_set_control(int handle, int cp, const Camera::Vec3& value) noexcept;
void api_set_transform(int handle, const Camera::Vec3& origin,
                       const Camera::Angles& angles) noexcept;
void api_destroy_and_release(int handle, bool immediate = true) noexcept;
bool api_paused_simulate_available() noexcept;
// Advance one live particle handle by `dt` seconds on the admitted game thread
// while a paused replay holds gpGlobals->frametime at zero. Returns true only
// when the handle was found and stepped through fingerprinted vtable entries.
bool api_simulate_paused(int handle, float dt) noexcept;

struct ActiveEffect {
    std::uintptr_t effect = 0;
    std::uintptr_t collection = 0;
};
std::size_t api_snapshot_active_effects(ActiveEffect* out, std::size_t max_out,
                                        std::uintptr_t* particles_base = nullptr,
                                        std::uintptr_t* particles_size = nullptr) noexcept;

}
