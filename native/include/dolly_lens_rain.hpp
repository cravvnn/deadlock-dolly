#pragma once
// Lens rain: water drops on the camera lens.
//
// The simulation is engine-free and deterministic. It steps on a fixed
// replay-time quantum (never frame time), spawns drops from a hash of the
// shot seed and the absolute step index, and resets on a seek, on backward
// time or on a large jump. A reset simulates a short warm-up so a shot that
// opens in the rain starts with water already on the glass.
//
// Coordinates are in picture space: u runs 0..aspect, v runs 0..1 downwards,
// and every size is a fraction of the picture height. The picture is the
// image area without letterbox bars.
//
// Do not wrap this header in a namespace named `dolly`: it may be included
// inside another namespace (see AGENTS.md rule 1).

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lens_rain {

constexpr double kStepSeconds = 1.0 / 120.0;
constexpr double kWarmupSeconds = 1.5;
constexpr double kMaxJumpSeconds = 2.0;
constexpr std::size_t kMaxDrops = 384;
constexpr std::size_t kMaxBeads = 1024;
constexpr float kTrailWidth = 0.85f;

struct Settings {
    float amount = 0.35f;
    float size = 1.0f;
    float slide = 1.0f;
    float trails = 0.35f;
    float refraction = 0.75f;
    float softness = 0.5f;
    std::uint32_t seed = 1;
};

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct Inputs {
    double replay_time = 0.0;
    bool seeking = false;
    float rain = 0.0f;
    Vec3 wind;
    float cover = 0.0f;
    Vec3 position;
    Vec3 forward{1.0f, 0.0f, 0.0f};
    Vec3 right{0.0f, -1.0f, 0.0f};
    Vec3 up{0.0f, 0.0f, 1.0f};
    float aspect = 16.0f / 9.0f;
    float motion_reaction = 0.0f;
    Vec3 velocity;
    Vec3 angular_velocity;
    bool motion_known = false;
};

constexpr float kMotionMaxSpeed = 5000.0f;
constexpr float kMotionMaxTurn = 720.0f;
constexpr double kMotionMaxDeltaSeconds = 0.25;
constexpr float kMotionSpeedRef = 400.0f;
constexpr float kMotionTurnRef = 180.0f;

void derive_motion(const Inputs& before, const Inputs& after, double dt, Vec3& velocity,
                   Vec3& angular_velocity);

class InputSource {
public:
    virtual ~InputSource() = default;
    virtual Inputs at(double replay_time) const = 0;
};

struct Drop {
    float u = 0.0f, v = 0.0f;
    float vu = 0.0f, vv = 0.0f;
    float radius = 0.0f;
    float water = 1.0f;
    float travel = 0.0f;
    float tu = 0.0f, tv = 0.0f;
    std::uint32_t id = 0;
    std::uint32_t sliding = 0;
};

struct Bead {
    float u = 0.0f, v = 0.0f, radius = 0.0f;
    float life = 0.0f, max_life = 1.0f;
    float u0 = 0.0f, v0 = 0.0f;
};

class Simulator {
public:
    void advance(const Settings& settings, const Inputs& inputs,
                 const InputSource* exact = nullptr);
    void clear();

    const std::vector<Drop>& drops() const { return drops_; }
    const std::vector<Bead>& beads() const { return beads_; }
    std::int64_t step_index() const { return step_; }
    std::uint64_t resets() const { return resets_; }
    std::uint64_t steps_run() const { return steps_run_; }
    std::uint32_t next_id() const { return next_id_; }
    float aspect() const { return aspect_; }
    bool initialized() const { return initialized_; }

    std::uint64_t state_hash() const;

    static std::int64_t step_for(double replay_time);

private:
    struct Frame {
        float rain = 0.0f, cover = 0.0f, aspect = 1.0f;
        float gravity_u = 0.0f, gravity_v = 1.0f;
        float wind_u = 0.0f, wind_v = 0.0f;
        float wind_in = 0.0f;
        float motion = 0.0f;
        float rush = 0.0f;
        float drag_u = 0.0f;
        float drag_v = 0.0f;
        float streak = 0.0f;
    };

    void reset(const Settings& settings, const Inputs& inputs);
    void step(const Settings& settings, const Frame& frame, std::int64_t index);
    void spawn(const Settings& settings, const Frame& frame, std::int64_t index);
    static Frame frame_from(const Inputs& current);
    Inputs interpolated(const Inputs& now, double at) const;

    std::vector<Drop> drops_;
    std::vector<Bead> beads_;
    Inputs last_{};
    double last_time_ = 0.0;
    std::int64_t step_ = 0;
    std::uint32_t seed_ = 0;
    std::uint32_t next_id_ = 1;
    std::uint64_t resets_ = 0;
    std::uint64_t steps_run_ = 0;
    float aspect_ = 16.0f / 9.0f;
    bool initialized_ = false;
};

}
