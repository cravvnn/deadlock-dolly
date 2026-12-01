#include "dolly_rig_cloth.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace dolly::rig {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kGravity = 700.0f;      // units / s^2 at gravity 1 (0.55 is about 1 g)
constexpr float kWindGain = 1.6f;       // acceleration per unit of wind speed at wind 1
constexpr float kSpringMin = 25.0f;     // 1 / s^2 at stiffness 0
constexpr float kSpringMax = 900.0f;    // at stiffness 1
constexpr float kDampingMin = 0.5f;     // 1 / s at damping 0
constexpr float kDampingMax = 14.0f;    // at damping 1
constexpr float kSettledSpeed = 0.05f;  // units / s

bool finite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool finite_transform(const BoneTransform& t) noexcept {
    for (float v : {t.position[0], t.position[1], t.position[2], t.scale, t.rotation.x,
                    t.rotation.y, t.rotation.z, t.rotation.w})
        if (!std::isfinite(v))
            return false;
    return t.scale > 1e-4f && t.scale < 1e4f;
}

float dot3(const float a[3], const float b[3]) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

float length3(const float v[3]) noexcept { return std::sqrt(dot3(v, v)); }

void sub3(const float a[3], const float b[3], float out[3]) noexcept {
    for (int i = 0; i < 3; ++i)
        out[i] = a[i] - b[i];
}

char lower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }

// Lowercase alphabetic runs of a bone name ("forearm_tie_0_L" -> forearm,
// tie, l; "scarfBack_0" -> scarfback), with whether any digit run appears.
struct Tokens {
    std::array<std::string, 12> words;
    std::size_t count = 0;
    bool indexed = false;  // a digit run, or an "end" word
};

Tokens tokens(std::string_view name) noexcept {
    Tokens out;
    std::string word;
    auto flush = [&] {
        if (!word.empty() && out.count < out.words.size())
            out.words[out.count++] = word;
        word.clear();
    };
    for (char c : name) {
        if (c >= '0' && c <= '9') {
            out.indexed = true;
            flush();
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
            word.push_back(lower(c));
        } else {
            flush();
        }
    }
    flush();
    for (std::size_t i = 0; i < out.count; ++i)
        if (out.words[i] == "end")
            out.indexed = true;
    return out;
}

bool starts(const std::string& word, std::string_view prefix) noexcept {
    return word.size() >= prefix.size() && std::string_view(word).substr(0, prefix.size()) == prefix;
}

bool contains(const std::string& word, std::string_view part) noexcept {
    return word.find(part) != std::string::npos;
}

// Secondary keywords. Prefix match on a word ("coattail", "scarfback",
// "beltTieA"); the words that also appear compounded ("necktie",
// "ponytail", "brush_chain") match anywhere in a word.
constexpr std::string_view kPrefix[] = {
    "hair",   "ponytail", "braid",  "bang",   "tress",  "scarf",  "shawl",   "cape",
    "cloak",  "coat",     "skirt",  "apron",  "ribbon", "tassel", "tassle",  "belt",
    "strap",  "earring",  "earing", "sleeve", "feather", "flap",  "dishcloth", "rope"};
constexpr std::string_view kAnywhere[] = {"chain", "tie", "tail"};

// Words that mark a bone the solver must never move.
constexpr std::string_view kExcludedWord[] = {
    "finger", "thumb",  "twist",  "notwist", "ik",     "iktarget", "offset", "target",
    "attach", "hlp",    "helper", "twk",     "jnt",    "aim",      "weapon", "muzzle",
    "fx",     "pivot",  "volume", "fix",     "eye",    "lid",      "brow",   "lip",
    "jaw",    "cheek",  "nose",   "mouth",   "chin",   "teeth",    "tongue", "root",
    "motion", "camera", "world",  "socket"};
constexpr std::string_view kExcludedPart[] = {"iktarget", "hlp", "helper", "twist", "attach"};

ClothKind kind_of(std::string_view name) noexcept {
    const Tokens t = tokens(name);
    for (std::size_t i = 0; i < t.count; ++i) {
        const std::string& w = t.words[i];
        for (std::string_view hair : {"hair", "ponytail", "braid", "bang", "tress"})
            if (starts(w, hair) || contains(w, "ponytail"))
                return ClothKind::Hair;
    }
    for (std::size_t i = 0; i < t.count; ++i) {
        const std::string& w = t.words[i];
        for (std::string_view coat :
             {"coat", "cape", "cloak", "skirt", "apron", "scarf", "shawl", "sleeve", "flap",
              "dishcloth"})
            if (starts(w, coat))
                return ClothKind::Coat;
        if (w == "tail" && t.count == 1)
            return ClothKind::Coat;  // a bare tail_N under the pelvis is a coat tail
    }
    return ClothKind::Chain;
}

struct Vec3 {
    float v[3]{};
};

// Distance from `p` to the segment a..b (a point when a == b).
float segment_distance(const float p[3], const float a[3], const float b[3]) noexcept {
    float ab[3], ap[3];
    sub3(b, a, ab);
    sub3(p, a, ap);
    const float len2 = dot3(ab, ab);
    float t = len2 > 1e-8f ? dot3(ap, ab) / len2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    float d[3];
    for (int i = 0; i < 3; ++i)
        d[i] = ap[i] - ab[i] * t;
    return length3(d);
}

// Closest point on a..b to p (for the keep-out push).
void segment_closest(const float p[3], const float a[3], const float b[3], float out[3]) noexcept {
    float ab[3], ap[3];
    sub3(b, a, ab);
    sub3(p, a, ap);
    const float len2 = dot3(ab, ab);
    float t = len2 > 1e-8f ? dot3(ap, ab) / len2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    for (int i = 0; i < 3; ++i)
        out[i] = a[i] + ab[i] * t;
}

}  // namespace

std::uint32_t ClothRig::pieces() const noexcept {
    std::uint32_t total = 0;
    for (auto count : trees)
        total += count;
    return total;
}

bool cloth_sheet_name(std::string_view name) noexcept {
    return name.size() > 6 && name.substr(0, 6) == "$cloth";
}

bool cloth_excluded_name(std::string_view name) noexcept {
    if (cloth_sheet_name(name))
        return false;
    const Tokens t = tokens(name);
    for (std::size_t i = 0; i < t.count; ++i) {
        const std::string& w = t.words[i];
        for (std::string_view bad : kExcludedWord)
            if (w == bad)
                return true;
        for (std::string_view bad : kExcludedPart)
            if (contains(w, bad))
                return true;
    }
    return false;
}

bool cloth_chain_name(std::string_view name) noexcept {
    if (cloth_sheet_name(name) || cloth_excluded_name(name))
        return false;
    const Tokens t = tokens(name);
    if (!t.indexed)
        return false;  // "coat_main", "flask": a rigid piece, not a chain link
    for (std::size_t i = 0; i < t.count; ++i) {
        const std::string& w = t.words[i];
        for (std::string_view key : kPrefix)
            if (starts(w, key))
                return true;
        for (std::string_view key : kAnywhere)
            if (contains(w, key))
                return true;
    }
    return false;
}

ClothRig build_cloth_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                         const std::vector<char>* constrained) {
    ClothRig rig;
    const std::size_t count = bind.size();
    if (!valid_skeleton(bind) || classes.size() != count ||
        (constrained && constrained->size() != count))
        return rig;
    std::vector<BoneTransform> model;
    if (!solve_model(bind, {}, model) || model.size() != count)
        return rig;

    auto blocked = [&](std::size_t i) {
        return classes[i].role != Role::None || (constrained && (*constrained)[i]) ||
               cloth_excluded_name(bind.names[i]);
    };
    // 1. Simulated bones: chain-named bones and their descendants, and the
    //    parentless cloth sheet nodes.
    std::vector<char> dynamic(count, 0), sheet(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        const int parent = bind.parents[i];
        if (cloth_sheet_name(bind.names[i]) && parent < 0) {
            sheet[i] = dynamic[i] = 1;
            continue;
        }
        if (blocked(i))
            continue;
        if (cloth_chain_name(bind.names[i]) ||
            (parent >= 0 && dynamic[std::size_t(parent)] && !sheet[std::size_t(parent)]))
            dynamic[i] = 1;
    }

    // 2. Sheet nodes: an anchor body bone (nearest role segment in the bind
    //    pose) and a virtual parent (the nearest node above it).
    std::vector<int> virtual_parent(count, -1), anchor(count, -1);
    {
        std::vector<int> sheets;
        for (std::size_t i = 0; i < count; ++i)
            if (sheet[i])
                sheets.push_back(int(i));
        // Anchor segments: every role bone to its first role child.
        struct Segment {
            int bone;
            const float* a;
            const float* b;
        };
        std::vector<Segment> segments;
        for (std::size_t i = 0; i < count; ++i) {
            const Role role = classes[i].role;
            if (role == Role::None || role == Role::Ball || classes[i].rank > 1)
                continue;
            const float* end = model[i].position;
            for (std::size_t c = i + 1; c < count; ++c)
                if (bind.parents[c] == int(i) && classes[c].role != Role::None) {
                    end = model[c].position;
                    break;
                }
            segments.push_back({int(i), model[i].position, end});
        }
        // Typical node spacing: the median nearest-neighbour distance.
        std::vector<float> nearest;
        nearest.reserve(sheets.size());
        for (int n : sheets) {
            float best = 1e30f;
            for (int m : sheets) {
                if (m == n)
                    continue;
                float d[3];
                sub3(model[std::size_t(m)].position, model[std::size_t(n)].position, d);
                best = std::min(best, length3(d));
            }
            if (best < 1e29f)
                nearest.push_back(best);
        }
        float spacing = 4.0f;
        if (!nearest.empty()) {
            std::nth_element(nearest.begin(), nearest.begin() + nearest.size() / 2, nearest.end());
            spacing = std::max(0.25f, nearest[nearest.size() / 2]);
        }
        // Sheets are meshes whose rows sit further apart than their columns:
        // reach a few node spacings up for the row above.
        const float link = spacing * 6.0f;
        for (int n : sheets) {
            const float* p = model[std::size_t(n)].position;
            float best = 1e30f;
            for (const auto& s : segments) {
                const float d = segment_distance(p, s.a, s.b);
                if (d < best) {
                    best = d;
                    anchor[std::size_t(n)] = s.bone;
                }
            }
            // The nearest node clearly above (at least about 37 degrees up).
            float best_link = link;
            for (int m : sheets) {
                if (m == n)
                    continue;
                float d[3];
                sub3(model[std::size_t(m)].position, p, d);
                const float distance = length3(d);
                if (distance < 1e-4f || distance > best_link || d[2] < 0.6f * distance)
                    continue;
                best_link = distance;
                virtual_parent[std::size_t(n)] = m;
            }
        }
        // A sheet node with no body anchor cannot follow anything.
        for (int n : sheets)
            if (anchor[std::size_t(n)] < 0)
                dynamic[std::size_t(n)] = 0;
    }

    // 3. The tree parent of every simulated bone (another simulated bone or
    //    none) and its children, in skeleton order.
    std::vector<int> tree_parent(count, -1);
    std::vector<std::vector<int>> children(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (!dynamic[i])
            continue;
        int parent = sheet[i] ? virtual_parent[i] : int(bind.parents[i]);
        if (parent >= 0 && !dynamic[std::size_t(parent)])
            parent = -1;
        // A virtual parent must not close a loop (heights strictly increase,
        // so it cannot, but stay defensive).
        tree_parent[i] = parent;
    }
    for (std::size_t i = 0; i < count; ++i)
        if (dynamic[i] && tree_parent[i] >= 0)
            children[std::size_t(tree_parent[i])].push_back(int(i));
    // Sheet children: the one hanging most nearly straight down first.
    for (std::size_t i = 0; i < count; ++i) {
        if (!sheet[i] || children[i].size() < 2)
            continue;
        std::stable_sort(children[i].begin(), children[i].end(), [&](int a, int b) {
            float da[3], db[3];
            sub3(model[std::size_t(a)].position, model[i].position, da);
            sub3(model[std::size_t(b)].position, model[i].position, db);
            const float la = std::max(1e-4f, length3(da)), lb = std::max(1e-4f, length3(db));
            return da[2] / la < db[2] / lb;
        });
    }

    // 4. Linearize each tree into chains: follow the first child to the end,
    //    then start a chain at every other child, depth first. A tree that
    //    would overflow the limits is dropped whole.
    rig.node_of.assign(count, -1);
    std::vector<int> depth(count, 0);
    for (std::size_t root = 0; root < count; ++root) {
        if (!dynamic[root] || tree_parent[root] >= 0)
            continue;
        // Count the tree.
        std::size_t tree_nodes = 0, tree_chains = 0;
        {
            std::vector<int> stack{int(root)};
            while (!stack.empty()) {
                const int b = stack.back();
                stack.pop_back();
                ++tree_nodes;
                if (children[std::size_t(b)].size() != 1)
                    tree_chains += children[std::size_t(b)].empty() ? 0 : children[std::size_t(b)].size() - 1;
                for (int c : children[std::size_t(b)])
                    stack.push_back(c);
            }
            ++tree_chains;
        }
        // A lone bone (chain or sheet) has nothing to swing: it keeps its FK.
        if (tree_nodes < 2 || rig.nodes.size() + tree_nodes > kMaxClothNodes ||
            rig.chain_first.size() + tree_chains > kMaxClothChains) {
            if (tree_nodes >= 2)
                ++rig.dropped;
            continue;
        }
        const std::size_t tree_begin = rig.nodes.size();
        std::vector<int> starts{int(root)};
        int max_depth = 0;
        while (!starts.empty()) {
            int b = starts.front();
            starts.erase(starts.begin());
            rig.chain_first.push_back(std::uint16_t(rig.nodes.size()));
            bool chain_root = true;
            while (b >= 0) {
                ClothNode node;
                node.bone = b;
                node.key = bone_key(bind.names[std::size_t(b)]);
                node.sheet = sheet[std::size_t(b)] != 0;
                const int parent_bone = tree_parent[std::size_t(b)];
                node.parent = parent_bone >= 0 ? rig.node_of[std::size_t(parent_bone)] : -1;
                node.primary = !chain_root;
                // FK bones: only the first child of a chain is free (its
                // position follows the parent's turn); a branch is rigid.
                // Sheet nodes: every node below a root is free.
                node.mode = node.parent < 0 ? ClothMode::Pinned
                            : (node.primary || node.sheet) ? ClothMode::Free
                                                           : ClothMode::Pinned;
                node.anchor = node.sheet ? anchor[std::size_t(b)] : bind.parents[std::size_t(b)];
                depth[std::size_t(b)] =
                    parent_bone >= 0 ? depth[std::size_t(parent_bone)] + 1 : 0;
                max_depth = std::max(max_depth, depth[std::size_t(b)]);
                rig.node_of[std::size_t(b)] = int(rig.nodes.size());
                rig.nodes.push_back(node);
                const auto& kids = children[std::size_t(b)];
                for (std::size_t k = 1; k < kids.size(); ++k)
                    starts.push_back(kids[k]);
                b = kids.empty() ? -1 : kids[0];
                chain_root = false;
            }
        }
        for (std::size_t n = tree_begin; n < rig.nodes.size(); ++n)
            rig.nodes[n].weight =
                max_depth ? float(depth[std::size_t(rig.nodes[n].bone)]) / float(max_depth) : 0.0f;
        // The sheet counts as one cloth piece however many columns it has.
        if (!sheet[root])
            ++rig.trees[std::size_t(kind_of(bind.names[root]))];
    }
    for (const auto& node : rig.nodes)
        rig.sheet_nodes += node.sheet ? 1u : 0u;
    if (rig.sheet_nodes)
        ++rig.trees[std::size_t(ClothKind::Coat)];

    // 5. Carried descendants: a bone under a simulated bone that is not
    //    simulated itself follows its nearest simulated ancestor.
    rig.carry.assign(count, -1);
    for (std::size_t i = 0; i < count; ++i) {
        if (rig.node_of[i] >= 0)
            continue;
        const int parent = bind.parents[i];
        if (parent < 0)
            continue;
        if (rig.node_of[std::size_t(parent)] >= 0 && !rig.nodes[std::size_t(rig.node_of[std::size_t(parent)])].sheet)
            rig.carry[i] = rig.node_of[std::size_t(parent)];
        else if (rig.carry[std::size_t(parent)] >= 0)
            rig.carry[i] = rig.carry[std::size_t(parent)];
    }

    // 6. Body keep-out: the torso and both legs, sized from the hips.
    {
        const RigMap map = build_rig_map(bind, classes);
        float hips = 0.0f;
        if (map.leg_upper[0] >= 0 && map.leg_upper[1] >= 0) {
            float d[3];
            sub3(model[std::size_t(map.leg_upper[0])].position,
                 model[std::size_t(map.leg_upper[1])].position, d);
            hips = 0.5f * length3(d);
        }
        if (hips > 0.5f && hips < 200.0f && map.pelvis >= 0) {
            const int top = !map.neck.empty() ? map.neck.front()
                            : map.head >= 0   ? map.head
                            : !map.spine.empty() ? map.spine.back()
                                                 : -1;
            if (top >= 0)
                rig.capsules.push_back({map.pelvis, top, hips * 1.25f});
            for (int side = 0; side < 2; ++side) {
                if (map.leg_upper[side] >= 0 && map.leg_lower[side] >= 0)
                    rig.capsules.push_back({map.leg_upper[side], map.leg_lower[side], hips * 0.7f});
                if (map.leg_lower[side] >= 0 && map.ankle[side] >= 0)
                    rig.capsules.push_back({map.leg_lower[side], map.ankle[side], hips * 0.55f});
            }
        }
    }
    rig.bone_count = count;
    return rig;
}

ClothEnvironment cloth_environment(bool weather_on, float direction_deg, float speed,
                                   float gusts) noexcept {
    ClothEnvironment out;
    float yaw = kClothBreezeYaw, strength = kClothBreeze, gust = 1.0f;
    if (weather_on && std::isfinite(direction_deg) && std::isfinite(speed)) {
        yaw = direction_deg;
        strength = std::clamp(speed, 0.0f, 900.0f);
        gust = std::isfinite(gusts) ? std::clamp(gusts, 0.0f, 2.5f) : 1.0f;
    }
    const float rad = yaw * kPi / 180.0f;
    out.wind[0] = std::cos(rad) * strength;
    out.wind[1] = std::sin(rad) * strength;
    out.wind[2] = 0.0f;
    out.gust = gust;
    return out;
}

Quat rotation_between(const float from[3], const float to[3]) noexcept {
    const float lf = length3(from), lt = length3(to);
    if (!(lf > 1e-6f) || !(lt > 1e-6f) || !std::isfinite(lf) || !std::isfinite(lt))
        return Quat{};
    const float a[3] = {from[0] / lf, from[1] / lf, from[2] / lf};
    const float b[3] = {to[0] / lt, to[1] / lt, to[2] / lt};
    const float d = dot3(a, b);
    if (d < -0.999999f) {
        // Opposite: any perpendicular axis.
        float axis[3] = {0.0f, -a[2], a[1]};
        if (length3(axis) < 1e-4f) {
            axis[0] = a[2];
            axis[1] = 0.0f;
            axis[2] = -a[0];
        }
        return quat_axis_angle(axis, kPi);
    }
    const Quat q{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0],
                 1.0f + d};
    return quat_normalize(q);
}

bool clamp_swing(const float rest[3], float to[3], float max_rad) noexcept {
    const float lr = length3(rest), lt = length3(to);
    if (!(lr > 1e-6f) || !(lt > 1e-6f))
        return false;
    const float cosine = std::clamp(dot3(rest, to) / (lr * lt), -1.0f, 1.0f);
    const float angle = std::acos(cosine);
    if (angle <= max_rad)
        return false;
    // Turn `rest` toward `to` by exactly max_rad, keeping |to|.
    const Quat full = rotation_between(rest, to);
    float axis[3] = {full.x, full.y, full.z};
    if (length3(axis) < 1e-8f)
        return false;
    const Quat limited = quat_axis_angle(axis, max_rad);
    float dir[3];
    quat_rotate(limited, rest, dir);
    for (int i = 0; i < 3; ++i)
        to[i] = dir[i] / lr * lt;
    return true;
}

BoneTransform inverse_transform(const BoneTransform& t) noexcept {
    BoneTransform out{};
    const float scale = t.scale > 1e-8f ? t.scale : 1.0f;
    out.scale = 1.0f / scale;
    out.rotation = quat_conjugate(quat_normalize(t.rotation));
    float rotated[3];
    quat_rotate(out.rotation, t.position, rotated);
    for (int i = 0; i < 3; ++i)
        out.position[i] = -rotated[i] * out.scale;
    return out;
}

namespace {

// Segments shorter than this (units at scale 1) stiffen their spring in
// proportion, so a sag turns every segment about equally.
constexpr float kAngularLength = 8.0f;
constexpr float kMinSwingLength = 0.25f;

// Per-solve view of the animated pose and the simulation arrays.
struct Solve {
    const ClothRig& rig;
    ClothState& s;
    float scale = 1.0f;

    float* p(std::size_t n) const { return &s.position[n * 3]; }
    float* v(std::size_t n) const { return &s.velocity[n * 3]; }
    const float* t(std::size_t n) const { return &s.target[n * 3]; }
};

// The carried rest of node n: its parent node's simulated position plus the
// parent's turn applied to the animated parent -> node offset (n's own
// animated position for a root).
void carried_rest(const Solve& solve, std::size_t n, float out[3], float offset[3]) {
    const ClothNode& node = solve.rig.nodes[n];
    if (node.parent < 0) {
        for (int i = 0; i < 3; ++i) {
            out[i] = solve.t(n)[i];
            offset[i] = 0.0f;
        }
        return;
    }
    const auto j = std::size_t(node.parent);
    float animated[3];
    sub3(solve.t(n), solve.t(j), animated);
    quat_rotate(solve.s.turn[j], animated, offset);
    for (int i = 0; i < 3; ++i)
        out[i] = solve.p(j)[i] + offset[i];
}

// The world frame a node's children hang in: its turn times its animated
// rotation.
Quat node_frame(const Solve& solve, std::size_t n) {
    return quat_normalize(quat_multiply(solve.s.turn[n], solve.s.rest_rot[n]));
}

// Express a world swing in `frame`, and back.
Quat to_local(const Quat& frame, const Quat& swing) {
    return quat_normalize(quat_multiply(quat_conjugate(frame), quat_multiply(swing, frame)));
}
Quat to_world(const Quat& frame, const Quat& local) {
    return quat_normalize(quat_multiply(frame, quat_multiply(local, quat_conjugate(frame))));
}

// After node n settles on its segment from parent j, turn j's frame so its
// animated direction to n points at n (primary children only).
void turn_parent(Solve& solve, std::size_t n, const float offset[3]) {
    const ClothNode& node = solve.rig.nodes[n];
    if (node.parent < 0 || !node.primary)
        return;
    const auto j = std::size_t(node.parent);
    float now[3];
    sub3(solve.p(n), solve.p(j), now);
    const Quat swing = rotation_between(offset, now);
    // Held relative to j's carried frame (its turn before this swing times
    // its animated rotation), so Freeze replays it on any later pose.
    solve.s.hold[j] = to_local(node_frame(solve, j), swing);
    solve.s.turn[j] = quat_normalize(quat_multiply(swing, solve.s.turn[j]));
}

// Replay the held swings on the current pose: no integration.
void replay(Solve& solve) {
    const auto& nodes = solve.rig.nodes;
    for (std::size_t n = 0; n < nodes.size(); ++n) {
        const ClothNode& node = nodes[n];
        solve.s.turn[n] = node.parent >= 0 ? solve.s.turn[std::size_t(node.parent)] : Quat{};
        float rest[3], offset[3];
        carried_rest(solve, n, rest, offset);
        // A pinned, kinematic or first-child node sits on its carried rest
        // (its parent's held swing maps the carried direction onto the
        // simulated one exactly); a free branch node takes its own held
        // segment turn about the parent.
        if (node.parent >= 0 && !node.primary && node.mode == ClothMode::Free &&
            !solve.s.kinematic[n]) {
            const auto j = std::size_t(node.parent);
            float turned[3];
            quat_rotate(to_world(node_frame(solve, j), solve.s.segment[n]), offset, turned);
            for (int i = 0; i < 3; ++i)
                rest[i] = solve.p(j)[i] + turned[i];
        }
        for (int i = 0; i < 3; ++i)
            solve.p(n)[i] = rest[i];
        // Apply node n's own held swing to its frame before its children.
        if (!solve.s.kinematic[n]) {
            const Quat swing = to_world(node_frame(solve, n), solve.s.hold[n]);
            solve.s.turn[n] = quat_normalize(quat_multiply(swing, solve.s.turn[n]));
        }
    }
}

// One integration step of h seconds.
void integrate(Solve& solve, const ClothSettings& settings, const ClothEnvironment& env,
               float h, std::vector<BoneTransform>& world) {
    const auto& rig = solve.rig;
    ClothState& s = solve.s;
    const float scale = solve.scale;
    const float spring_base =
        kSpringMin + (kSpringMax - kSpringMin) * std::pow(std::clamp(settings.stiffness, 0.0f, 1.0f), 1.4f);
    const float decay = std::exp(-(kDampingMin + (kDampingMax - kDampingMin) *
                                                     std::clamp(settings.damping, 0.0f, 1.0f)) *
                                 h);
    const float gravity = kGravity * std::clamp(settings.gravity, 0.0f, kClothStrengthMax) * scale;
    const float wind_amount = kWindGain * std::clamp(settings.wind, 0.0f, kClothStrengthMax);
    const float max_swing = kClothMaxSwingDeg * kPi / 180.0f;
    const double clock = s.clock;
    float max_speed = 0.0f;
    for (std::size_t n = 0; n < rig.nodes.size(); ++n) {
        const ClothNode& node = rig.nodes[n];
        s.turn[n] = node.parent >= 0 ? s.turn[std::size_t(node.parent)] : Quat{};
        float rest[3], offset[3];
        carried_rest(solve, n, rest, offset);
        const float length = length3(offset);
        float* p = solve.p(n);
        float* v = solve.v(n);
        s.hold[n] = Quat{};
        s.segment[n] = Quat{};
        // A segment too short to show a swing (a stacked helper a few
        // hundredths of a unit long) stays pinned: its direction is noise.
        if (node.mode == ClothMode::Pinned || s.kinematic[n] || length < kMinSwingLength * scale) {
            for (int i = 0; i < 3; ++i) {
                p[i] = rest[i];
                v[i] = 0.0f;
            }
            continue;
        }
        const auto j = std::size_t(node.parent);
        float animated[3];
        sub3(solve.t(n), solve.t(j), animated);
        float previous[3] = {p[0], p[1], p[2]};
        // Forces: gravity, gusting wind (tips catch more), the spring to the
        // node's own animated position (not the carried rest: a sag must not
        // compound down a long chain, so a coat tail keeps its authored hang),
        // then damping.
        const float phase = float(n) * 0.73f;
        const float gust = 0.75f + 0.25f * std::sin(float(clock) * 1.3f + phase) +
                           0.15f * env.gust * std::sin(float(clock) * 3.1f + 2.3f * phase);
        const float catch_wind = wind_amount * gust * (0.4f + 0.6f * node.weight) * scale;
        // Angular stiffness: a short segment (a bowtie, a 2 u bang) gets a
        // stronger spring so the same sag never turns it further than a long
        // one would turn.
        const float spring = spring_base * (1.0f - 0.45f * node.weight) *
                             std::max(1.0f, kAngularLength * scale / length);
        for (int i = 0; i < 3; ++i) {
            float a = env.wind[i] * catch_wind + spring * (solve.t(n)[i] - p[i]);
            if (i == 2)
                a -= gravity;
            v[i] = v[i] * decay + a * h;
            p[i] += v[i] * h;
        }
        // Swing clamp around the carried rest direction and the rigid length,
        // alternated with the body keep-out (never deeper into a capsule than
        // the rest sits) so the node ends on its segment and out of the body.
        auto project = [&] {
            float dir[3];
            sub3(p, solve.p(j), dir);
            if (length3(dir) < 1e-5f)
                for (int i = 0; i < 3; ++i)
                    dir[i] = offset[i];
            // Relative to the parent's turn (no kinks) and to the animated
            // direction itself (a chain never wraps around its anchor).
            clamp_swing(offset, dir, max_swing);
            clamp_swing(animated, dir, max_swing);
            const float l = length3(dir);
            for (int i = 0; i < 3; ++i)
                p[i] = solve.p(j)[i] + dir[i] / l * length;
        };
        auto keep_out = [&] {
            bool pushed = false;
            for (const auto& c : rig.capsules) {
                const float* a = world[std::size_t(c.a)].position;
                const float* b = world[std::size_t(c.b)].position;
                const float radius = std::min(c.radius * scale, segment_distance(solve.t(n), a, b));
                float closest[3], out[3];
                segment_closest(p, a, b, closest);
                sub3(p, closest, out);
                const float d = length3(out);
                if (d >= radius || radius <= 1e-3f)
                    continue;
                pushed = true;
                if (d > 1e-5f) {
                    for (int i = 0; i < 3; ++i)
                        p[i] = closest[i] + out[i] / d * radius;
                } else {
                    for (int i = 0; i < 3; ++i)
                        p[i] = rest[i];
                }
            }
            return pushed;
        };
        project();
        for (int pass = 0; pass < 4 && keep_out(); ++pass)
            project();
        float speed2 = 0.0f;
        for (int i = 0; i < 3; ++i) {
            v[i] = (p[i] - previous[i]) / h;
            speed2 += v[i] * v[i];
        }
        const float speed = std::sqrt(speed2);
        if (speed > kClothMaxSpeed)
            for (int i = 0; i < 3; ++i)
                v[i] *= kClothMaxSpeed / speed;
        max_speed = std::max(max_speed, std::min(speed, kClothMaxSpeed));
        if (node.primary) {
            turn_parent(solve, n, offset);
            // n hangs in its parent's frame after that swing, exactly as
            // replay() rebuilds it; its own children read this turn.
            s.turn[n] = s.turn[j];
        } else {
            float now[3];
            sub3(p, solve.p(j), now);
            s.segment[n] = to_local(node_frame(solve, j), rotation_between(offset, now));
        }
    }
    s.clock += h;
    s.settled = max_speed < kSettledSpeed && (wind_amount <= 0.0f ||
                                             length3(env.wind) <= 1e-3f);
}

}  // namespace

bool apply_cloth(const ClothRig& rig, const ClothSettings& settings,
                 const ClothEnvironment& environment, const ClothStep& step,
                 const BoneTransform& root, std::vector<BoneTransform>& model,
                 ClothState& state) noexcept {
    if (rig.empty() || !settings.enabled) {
        state.reset();
        return false;
    }
    if (model.size() != rig.bone_count || rig.node_of.size() != rig.bone_count ||
        rig.carry.size() != rig.bone_count || !finite_transform(root) ||
        !finite3(environment.wind) || !std::isfinite(environment.gust) ||
        !std::isfinite(step.dt)) {
        state.reset();
        return false;
    }
    try {
        const std::size_t count = rig.nodes.size();
        ClothState& s = state;
        if (s.position.size() != count * 3 || s.hold.size() != count ||
            s.segment.size() != count) {
            s.position.assign(count * 3, 0.0f);
            s.velocity.assign(count * 3, 0.0f);
            s.hold.assign(count, Quat{});
            s.segment.assign(count, Quat{});
            s.valid = false;
        }
        s.target.resize(count * 3);
        s.rest_rot.resize(count);
        s.rest_scale.resize(count);
        s.turn.resize(count);
        s.kinematic.resize(count);
        s.world.resize(model.size());

        // World pose of every bone the pass reads.
        BoneTransform base = root;
        base.rotation = quat_normalize(base.rotation);
        for (std::size_t i = 0; i < model.size(); ++i) {
            if (!finite_transform(model[i])) {
                state.reset();
                return false;
            }
            s.world[i] = concat(base, model[i]);
        }
        for (std::size_t n = 0; n < count; ++n) {
            const ClothNode& node = rig.nodes[n];
            if (node.bone < 0 || std::size_t(node.bone) >= model.size()) {
                state.reset();
                return false;
            }
            // Every node rests on the pose FK produced: a clip animates the
            // $cloth sheet itself (the coat follows the run), and Idle / Bind
            // hold it in bind with the body.
            const BoneTransform& animated = s.world[std::size_t(node.bone)];
            for (int i = 0; i < 3; ++i)
                s.target[n * 3 + i] = animated.position[i];
            s.rest_rot[n] = animated.rotation;
            s.rest_scale[n] = animated.scale;
            // A bone the user turned by hand, and everything below it, keeps
            // its FK result: manual posing always wins.
            bool kinematic = node.parent >= 0 && s.kinematic[std::size_t(node.parent)];
            if (!kinematic && step.pose)
                kinematic = step.pose->find(node.key) != nullptr;
            s.kinematic[n] = kinematic ? 1 : 0;
        }
        Solve solve{rig, s, std::clamp(base.scale, 0.05f, 20.0f)};

        // Snap to rest (then settle) on the first solve, a cut or a teleport.
        float jump[3];
        sub3(base.position, s.root, jump);
        const bool snap = !s.valid || step.cut || length3(jump) > kClothTeleport;
        for (int i = 0; i < 3; ++i)
            s.root[i] = base.position[i];
        if (snap) {
            // A frozen drape survives a cut or a teleport; a first solve (a
            // project loaded frozen) settles once so it holds a real drape.
            if (!settings.freeze || !s.valid) {
                for (std::size_t n = 0; n < count; ++n) {
                    s.hold[n] = s.segment[n] = Quat{};
                    for (int i = 0; i < 3; ++i) {
                        s.position[n * 3 + i] = s.target[n * 3 + i];
                        s.velocity[n * 3 + i] = 0.0f;
                    }
                }
                for (int k = 0; k < kClothSettleSteps; ++k)
                    integrate(solve, settings, environment, kClothSubstep, s.world);
            }
            s.valid = true;
            ++s.snaps;
        } else if (!settings.freeze) {
            const float dt = std::clamp(step.dt, 0.0f, kClothMaxStep);
            if (dt > 0.0f) {
                const int steps = std::max(1, int(std::ceil(dt / kClothSubstep - 1e-4f)));
                for (int k = 0; k < steps; ++k)
                    integrate(solve, settings, environment, dt / float(steps), s.world);
            }
        }
        // The output always comes from the held swings, so a still frame, a
        // frozen drape and a fresh step all write the same way.
        replay(solve);
        if (settings.freeze)
            s.settled = true;

        // Write back into the world scratch: carried descendants first (they
        // read their carrier's animated world transform), then the nodes,
        // then everything that moved back to model space. `model` changes
        // only once every result is finite.
        std::vector<BoneTransform>& world = s.world;
        for (std::size_t i = 0; i < model.size(); ++i) {
            const int carried = rig.carry[i];
            if (carried < 0)
                continue;
            const auto n = std::size_t(carried);
            const float* animated = world[std::size_t(rig.nodes[n].bone)].position;
            float offset[3], turned[3];
            sub3(world[i].position, animated, offset);
            quat_rotate(s.turn[n], offset, turned);
            for (int k = 0; k < 3; ++k)
                world[i].position[k] = s.position[n * 3 + k] + turned[k];
            world[i].rotation = quat_normalize(quat_multiply(s.turn[n], world[i].rotation));
        }
        for (std::size_t n = 0; n < count; ++n) {
            BoneTransform& out = world[std::size_t(rig.nodes[n].bone)];
            for (int i = 0; i < 3; ++i)
                out.position[i] = s.position[n * 3 + i];
            // A sheet node only moves: its skinned triangles are shared with
            // its neighbours, so a per-node swing would fold the coat. Chains
            // (hair, ties) turn with their swing.
            out.rotation = rig.nodes[n].sheet
                               ? s.rest_rot[n]
                               : quat_normalize(quat_multiply(s.turn[n], s.rest_rot[n]));
            out.scale = s.rest_scale[n];
        }
        const BoneTransform inverse_root = inverse_transform(base);
        for (std::size_t i = 0; i < model.size(); ++i) {
            if (rig.carry[i] < 0 && rig.node_of[i] < 0)
                continue;
            world[i] = concat(inverse_root, world[i]);
            if (!finite_transform(world[i])) {
                state.reset();
                return false;
            }
        }
        for (std::size_t i = 0; i < model.size(); ++i)
            if (rig.carry[i] >= 0 || rig.node_of[i] >= 0)
                model[i] = world[i];
        return true;
    } catch (...) {
        state.reset();
        return false;
    }
}

}  // namespace dolly::rig
