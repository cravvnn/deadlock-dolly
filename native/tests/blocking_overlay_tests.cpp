// 3D blocking overlays: the motion trail sampler / projector, its speed heat,
// the onion-skin key bracketing and the ghost stick-figure projection.
#include "dolly_blocking_overlay.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace anim = dolly::anim;
namespace blocking = dolly::blocking;

namespace {
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
bool close(double a, double b, double tolerance = 1e-3) {
    return std::abs(a - b) <= tolerance;
}

dolly::VisualizationView view() {
    dolly::VisualizationView v;
    v.pose = {0, 0, 0, 0, 0, 0, 2};
    v.horizontal_fov = 90;
    v.width = 1000;
    v.height = 500;
    return v;
}

anim::MoveKey move(std::uint32_t uid, float time, float x, float y, float z) {
    anim::MoveKey key;
    key.uid = uid;
    key.time = time;
    key.easing = anim::Easing::Linear;
    key.position[0] = x;
    key.position[1] = y;
    key.position[2] = z;
    return key;
}

anim::PoseKey pose(std::uint32_t uid, float time) {
    anim::PoseKey key;
    key.uid = uid;
    key.time = time;
    return key;
}

bool on_screen(const dolly::VisualizationPoint& p, const dolly::VisualizationView& v) {
    return p.x >= -0.5f && p.x <= float(v.width) + 0.5f && p.y >= -0.5f &&
           p.y <= float(v.height) + 0.5f;
}

void test_sampler() {
    anim::Timeline timeline;
    // A fast first second (50 u/s), a slower two (25 u/s); another object's
    // key in between must not leak into the trail.
    timeline.moves = {move(7, 0.0f, 100, -50, 0), move(9, 0.5f, 0, 0, 0),
                      move(7, 1.0f, 100, 0, 0), move(7, 3.0f, 100, 50, 0)};
    auto samples = std::make_unique<blocking::TrailSamples>();
    require(blocking::sample_trail(timeline, 7, *samples), "A three-key Move track did not sample");
    require(samples->count == 73 && close(samples->times[0], 0.0) &&
                close(samples->times[72], 3.0),
            "The trail is not 24 samples per second over its keys");
    require(close(samples->points[24][1], 0.0) && close(samples->points[72][1], 50.0),
            "Trail samples are off the Move track");
    require(samples->key_count == 3 && samples->key_index[0] == 0 &&
                samples->key_index[1] == 2 && samples->key_index[2] == 3,
            "The trail ticks are not this object's keys");
    require(close(samples->peak_speed, 50.0, 1e-2), "The trail's peak speed is wrong");
    require(close(blocking::segment_heat(*samples, 5), 1.0, 1e-3) &&
                close(blocking::segment_heat(*samples, 50), 0.5, 1e-3),
            "Speed heat does not follow the segment speed");
    // Long tracks stay within the segment budget.
    timeline.moves.push_back(move(7, 400.0f, 100, 60, 0));
    require(blocking::sample_trail(timeline, 7, *samples) &&
                samples->count == blocking::kMaxTrailSegments + 1 &&
                close(samples->times[samples->count - 1], 400.0),
            "A long Move track overflowed the 240-segment cap");
    // No trail: a lone key, keys at one time, an unknown uid or uid 0.
    anim::Timeline lone;
    lone.moves = {move(7, 1.0f, 0, 0, 0)};
    require(!blocking::sample_trail(lone, 7, *samples) && samples->count == 0,
            "A single key drew a trail");
    lone.moves.push_back(move(7, 1.0f, 5, 0, 0));
    require(!blocking::sample_trail(lone, 7, *samples), "Keys at one time drew a trail");
    require(!blocking::sample_trail(timeline, 8, *samples) &&
                !blocking::sample_trail(timeline, 0, *samples),
            "A trail sampled for an object without keys");
}

void test_projection() {
    anim::Timeline timeline;
    timeline.moves = {move(7, 0.0f, 100, -50, 0), move(7, 1.0f, 100, 0, 0),
                      move(7, 3.0f, 100, 50, 0)};
    auto samples = std::make_unique<blocking::TrailSamples>();
    auto geometry = std::make_unique<blocking::TrailGeometry>();
    require(blocking::sample_trail(timeline, 7, *samples), "Fixture did not sample");
    const auto v = view();
    require(blocking::project_trail(*samples, v, 1, *geometry) && geometry->line_count == 72 &&
                geometry->tick_count == 3,
            "An on-screen trail lost segments or ticks");
    require(close(geometry->lines[0].a.x, 750) && close(geometry->lines[71].b.x, 250),
            "Trail segments projected to the wrong place");
    require(!geometry->ticks[0].selected && geometry->ticks[1].selected &&
                !geometry->ticks[2].selected && close(geometry->ticks[1].at.x, 500),
            "The selected move key is not the highlighted tick");
    // A path swinging behind the camera and off screen is clipped by the near
    // plane and the four viewport planes, never streaked.
    timeline.moves = {move(7, 0.0f, -200, 0, 0), move(7, 1.0f, 100, 0, 0),
                      move(7, 2.0f, 100, 4000, 0), move(7, 3.0f, 100, 0, 3000)};
    require(blocking::sample_trail(timeline, 7, *samples), "Clip fixture did not sample");
    require(blocking::project_trail(*samples, v, -1, *geometry) &&
                geometry->line_count < samples->count - 1 && geometry->line_count > 0,
            "Frustum clipping kept every segment or dropped them all");
    for (std::size_t i = 0; i < geometry->line_count; ++i)
        require(on_screen(geometry->lines[i].a, v) && on_screen(geometry->lines[i].b, v),
                "A clipped trail segment left the viewport");
    for (std::size_t i = 0; i < geometry->tick_count; ++i)
        require(on_screen(geometry->ticks[i].at, v) && !geometry->ticks[i].selected,
                "A trail tick left the viewport or was highlighted unselected");
    require(geometry->tick_count == 1, "Off-screen key ticks were drawn");
    // Entirely behind the camera: nothing.
    timeline.moves = {move(7, 0.0f, -100, 0, 0), move(7, 1.0f, -100, 50, 0)};
    require(blocking::sample_trail(timeline, 7, *samples) &&
                !blocking::project_trail(*samples, v, -1, *geometry) &&
                geometry->line_count == 0 && geometry->tick_count == 0,
            "A trail behind the camera projected");
}

void test_heat_color() {
    const auto cool = blocking::heat_color(0.0f), warm = blocking::heat_color(1.0f);
    require(cool.b > cool.r && warm.r > warm.b && warm.r >= .99f,
            "The heat runs from blue-silver to amber-gold");
    const auto nan = blocking::heat_color(std::numeric_limits<float>::quiet_NaN());
    const auto over = blocking::heat_color(4.0f);
    require(nan.r == cool.r && nan.b == cool.b && over.r == warm.r && over.g == warm.g,
            "Heat outside 0..1 is not clamped");
    float last = -1.0f;
    for (int i = 0; i <= 10; ++i) {
        const auto c = blocking::heat_color(float(i) / 10.0f);
        require(c.r >= last, "The heat is not monotonic");
        last = c.r;
    }
}

void test_pose_neighbors() {
    anim::Timeline timeline;
    timeline.poses = {pose(7, 2.0f), pose(7, 0.0f), pose(8, 1.5f), pose(7, 1.0f)};
    int previous = 0, next = 0;
    blocking::pose_key_neighbors(timeline, 7, 1.5, previous, next);
    require(previous == 3 && next == 0, "The bracketing pose keys are wrong");
    blocking::pose_key_neighbors(timeline, 7, 1.0, previous, next);
    require(previous == 1 && next == 0, "A key on the playhead counted as a ghost");
    blocking::pose_key_neighbors(timeline, 7, -1.0, previous, next);
    require(previous == -1 && next == 1, "Before the first key has a previous ghost");
    blocking::pose_key_neighbors(timeline, 7, 5.0, previous, next);
    require(previous == 0 && next == -1, "After the last key has a next ghost");
    blocking::pose_key_neighbors(timeline, 9, 1.0, previous, next);
    require(previous == -1 && next == -1, "Another character's keys bracketed the playhead");
}

void test_ghost() {
    // A four-bone creature chain (no humanoid roles): every bone is kept.
    const std::vector<std::int16_t> parents{-1, 0, 1, 2};
    const std::vector<dolly::rig::BoneClass> classes(4);
    const auto links = blocking::ghost_links(parents, classes);
    require(links.size() == 6 && links[0] == 1 && links[1] == 0 && links[4] == 3 && links[5] == 2,
            "The ghost links are not the stick figure's bone pairs");
    const std::vector<float> origins{100, 0, 0, 100, 10, 0, 100, 20, 0, 100, 30, 0};
    auto geometry = std::make_unique<blocking::GhostGeometry>();
    require(blocking::project_ghost(origins, links, view(), *geometry) &&
                geometry->line_count == 3,
            "An on-screen ghost lost bones");
    // Links past the origins (a stale skeleton) are skipped, not read.
    const std::vector<float> short_origins{100, 0, 0, 100, 10, 0};
    require(blocking::project_ghost(short_origins, links, view(), *geometry) &&
                geometry->line_count == 1,
            "A ghost read bones past its origins");
    const std::vector<float> behind{-100, 0, 0, -100, 10, 0, -100, 20, 0, -100, 30, 0};
    require(!blocking::project_ghost(behind, links, view(), *geometry) &&
                geometry->line_count == 0,
            "A ghost behind the camera projected");
}
}  // namespace

int main() {
    try {
        test_sampler();
        test_projection();
        test_heat_color();
        test_pose_neighbors();
        test_ghost();
        std::puts("Native blocking overlay tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
