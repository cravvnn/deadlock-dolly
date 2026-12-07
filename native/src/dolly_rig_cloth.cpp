#include "dolly_rig_cloth.hpp"

#include "dolly_source2_kv3.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace dolly::rig {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kGravity = 700.0f;      // units / s^2 at gravity 1 (0.55 is about 1 g)
constexpr float kWindGain = 1.6f;       // acceleration per unit of wind speed at wind 1
constexpr float kSpringMin = 25.0f;     // 1 / s^2 at stiffness 0
constexpr float kSpringMax = 900.0f;    // at stiffness 1
constexpr float kDampingMin = 1.5f;     // 1 / s at damping 0 (wool and leather, not silk)
constexpr float kDampingMax = 16.0f;    // at damping 1
constexpr float kSettledSpeed = 0.05f;  // units / s
// A heavy coat sheet catches less of the wind than a ribbon or a lock of
// hair; a tail barely any.
constexpr float kSheetWindCatch = 0.6f;
constexpr float kTailWindCatch = 0.2f;
// One gust for the whole character: two slow incommensurate waves (rad / s)
// and a long wavelength along the wind (units), so a garment sways as one
// piece instead of rippling node by node.
constexpr float kGustSlow = 0.41f, kGustFast = 0.97f;
constexpr float kGustWavelength = 900.0f;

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
    "hair",   "ponytail", "braid",    "bang",     "tress",        "scarf",  "shawl",    "cape",
    "cloak",  "coat",     "skirt",    "apron",    "ribbon",       "tassel", "tassle",   "belt",
    "strap",  "earring",  "earing",   "sleeve",   "feather",      "flap",   "cloth",    "dishcloth",
    "rope",   "sash",     "dangle",   "dangly",   "necklace",     "bookmark", "wrap",   "fur",
    "collar", "shoulderflap"};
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
    // A garment's tail ("coattail_0_L", "jacket_tail_0_l", "cloak_tail_0",
    // "scarfTailA_0") is cloth.
    for (std::size_t i = 0; i < t.count; ++i) {
        const std::string& w = t.words[i];
        for (std::string_view coat :
             {"coat", "cape", "cloak", "skirt", "apron", "scarf", "shawl", "sleeve", "flap",
              "dishcloth", "jacket"})
            if (starts(w, coat))
                return ClothKind::Coat;
    }
    // Accessory chains ("belt_tail_0", "ribbon_tail_0", "tie_tail_0") stay Chain.
    for (std::size_t i = 0; i < t.count; ++i) {
        const std::string& w = t.words[i];
        for (std::string_view acc :
             {"belt", "ribbon", "tie", "strap", "tassel", "tassle", "chain", "rope", "earring",
              "earing"})
            if (starts(w, acc))
                return ClothKind::Chain;
    }
    // A bare "tail" word (or camelCase "tailA_0") is a body's own tail: the
    // hero's ("tail_N" under the pelvis: Abrams, Ivy, Vyper, Infernus, Apollo,
    // Rem, Silver), a form's ("cat_tail_N") or a creature's ("owl_tail_0").
    for (std::size_t i = 0; i < t.count; ++i) {
        const std::string& w = t.words[i];
        if (w == "tail" || (w.size() == 5 && starts(w, "tail")))
            return ClothKind::Tail;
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

// A point in bone frame `t` carried into t's space (model or world).
void apply_frame(const BoneTransform& t, const float local[3], float out[3]) noexcept {
    float turned[3];
    quat_rotate(t.rotation, local, turned);
    for (int i = 0; i < 3; ++i)
        out[i] = t.position[i] + t.scale * turned[i];
}

// The inverse: a point of t's space in t's frame.
void to_frame(const BoneTransform& t, const float p[3], float out[3]) noexcept {
    float d[3];
    sub3(p, t.position, d);
    quat_rotate(quat_conjugate(quat_normalize(t.rotation)), d, out);
    const float scale = t.scale > 1e-6f ? t.scale : 1.0f;
    for (int i = 0; i < 3; ++i)
        out[i] /= scale;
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

ClothKind cloth_kind(std::string_view name) noexcept {
    return cloth_sheet_name(name) ? ClothKind::Coat : kind_of(name);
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

bool cloth_chain_keyword(std::string_view name) noexcept {
    if (cloth_sheet_name(name) || cloth_excluded_name(name))
        return false;
    const Tokens t = tokens(name);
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

bool cloth_chain_name(std::string_view name) noexcept {
    if (!cloth_chain_keyword(name))
        return false;
    return tokens(name).indexed;
}

// Extract the mesh group prefix of a "$cloth_m<id>p..." bone (e.g. "m0", "m1"),
// or empty if the name doesn't carry one. Prevents virtual parenting and fitted
// links from coupling separate cloth meshes (e.g. Celeste / unicorn m0/m1/m2).
std::string_view sheet_mesh_prefix(std::string_view name) noexcept {
    if (name.size() < 9 || name.compare(0, 7, "$cloth_") != 0)
        return {};
    std::size_t end = 7;
    while (end < name.size() && name[end] != 'p' && name[end] != 'P')
        ++end;
    return end > 7 && end < name.size() ? name.substr(7, end - 7) : std::string_view{};
}

void tapered_nearest(const float p[3], const float a[3], float ra, const float b[3], float rb,
                     float center[3], float& radius) noexcept {
    float ab[3], ap[3];
    sub3(b, a, ab);
    sub3(p, a, ap);
    const float length = length3(ab);
    // A sphere, or one end swallowing the other: the larger end.
    if (!(length > 1e-5f) || length <= std::abs(rb - ra)) {
        const bool first = ra >= rb;
        for (int i = 0; i < 3; ++i)
            center[i] = first ? a[i] : b[i];
        radius = first ? ra : rb;
        return;
    }
    float dir[3];
    for (int i = 0; i < 3; ++i)
        dir[i] = ab[i] / length;
    const float axial = dot3(ap, dir);
    float radial[3];
    for (int i = 0; i < 3; ++i)
        radial[i] = ap[i] - dir[i] * axial;
    // On a cone the nearest sphere slides toward the larger end by the slope
    // times the radial distance.
    const float slope = (rb - ra) / length;
    const float t = std::clamp((axial + slope * length3(radial)) / length, 0.0f, 1.0f);
    for (int i = 0; i < 3; ++i)
        center[i] = a[i] + ab[i] * t;
    radius = ra + (rb - ra) * t;
}

namespace {

// A collider in the space of `pose` (model or world): end a, radius a, end b,
// radius b and bone[0]'s rotation (x, y, z, w).
void world_shape(const ClothCollider& c, const std::vector<BoneTransform>& pose, float out[12]) {
    for (int end = 0; end < 2; ++end) {
        const BoneTransform& t = pose[std::size_t(c.bone[end])];
        apply_frame(t, c.center[end], out + end * 4);
        out[end * 4 + 3] = c.radius[end] * t.scale;
    }
    const Quat q = quat_normalize(pose[std::size_t(c.bone[0])].rotation);
    out[8] = q.x;
    out[9] = q.y;
    out[10] = q.z;
    out[11] = q.w;
}

// A driven sheet node's goal on `pose`: its hard term, then each soft blend.
// `goal` holds the node's own position on entry.
void drive_goal(const ClothRig& rig, std::size_t n, const std::vector<BoneTransform>& pose,
                float goal[3]) {
    const ClothNode& node = rig.nodes[n];
    for (std::size_t k = node.drive_first; k < std::size_t(node.drive_first) + node.drive_count; ++k) {
        const ClothDrive& term = rig.drives[k];
        float at[3];
        apply_frame(pose[std::size_t(term.bone)], term.offset, at);
        if (term.alpha < 0.0f) {
            for (int i = 0; i < 3; ++i)
                goal[i] = at[i];
        } else {
            for (int i = 0; i < 3; ++i)
                goal[i] = term.alpha * goal[i] + (1.0f - term.alpha) * at[i];
        }
    }
}

// Every node's goal on `pose` (3 floats per node).
bool cloth_goals_on(const ClothRig& rig, const std::vector<BoneTransform>& pose,
                    std::vector<float>& out) {
    out.resize(rig.nodes.size() * 3);
    for (std::size_t n = 0; n < rig.nodes.size(); ++n) {
        const ClothNode& node = rig.nodes[n];
        if (std::size_t(node.bone) >= pose.size())
            return false;
        for (int i = 0; i < 3; ++i)
            out[n * 3 + i] = pose[std::size_t(node.bone)].position[i];
        drive_goal(rig, n, pose, &out[n * 3]);
    }
    return true;
}

// Shapes for a model that authors none: the torso and both legs from joint to
// joint, sized from the hips (the bind clearance keeps any overlap at rest).
void fit_colliders(const Skeleton& bind, const std::vector<BoneClass>& classes,
                   const std::vector<BoneTransform>& model, ClothRig& rig) {
    const RigMap map = build_rig_map(bind, classes);
    if (map.pelvis < 0 || map.leg_upper[0] < 0 || map.leg_upper[1] < 0)
        return;
    float d[3];
    sub3(model[std::size_t(map.leg_upper[0])].position,
         model[std::size_t(map.leg_upper[1])].position, d);
    const float hips = 0.5f * length3(d);
    if (!(hips > 0.5f && hips < 200.0f))
        return;
    auto add = [&](int a, int b, float ra, float rb) {
        if (a < 0 || b < 0 || a == b)
            return;
        ClothCollider c;
        c.bone[0] = a;  // each end at its joint's origin
        c.bone[1] = b;
        c.radius[0] = ra;
        c.radius[1] = rb;
        if (rig.colliders.size() < kMaxClothColliders)
            rig.colliders.push_back(c);
    };
    const int top = !map.neck.empty()    ? map.neck.front()
                    : map.head >= 0      ? map.head
                    : !map.spine.empty() ? map.spine.back()
                                         : -1;
    add(map.pelvis, top, hips * 1.25f, hips * 1.25f);
    for (int side = 0; side < 2; ++side) {
        add(map.leg_upper[side], map.leg_lower[side], hips * 0.7f, hips * 0.6f);
        add(map.leg_lower[side], map.ankle[side], hips * 0.55f, hips * 0.45f);
    }
}

// Links between bind neighbours of a sheet without authored rods: each node
// to up to six others within 1.6 node spacings (same $cloth_m<id> mesh only).
void fit_links(const Skeleton& bind, const std::vector<BoneTransform>& model, float spacing,
               ClothRig& rig) {
    std::vector<std::uint16_t> sheet;
    for (std::size_t n = 0; n < rig.nodes.size(); ++n)
        if (rig.nodes[n].sheet)
            sheet.push_back(std::uint16_t(n));
    std::unordered_set<std::uint32_t> seen;
    const float reach = spacing * 1.6f;
    for (std::uint16_t a : sheet) {
        std::array<std::pair<float, std::uint16_t>, 6> best{};
        std::size_t found = 0;
        const std::string_view mesh_a = sheet_mesh_prefix(bind.names[std::size_t(rig.nodes[a].bone)]);
        const float* pa = model[std::size_t(rig.nodes[a].bone)].position;
        for (std::uint16_t b : sheet) {
            if (b == a)
                continue;
            const std::string_view mesh_b =
                sheet_mesh_prefix(bind.names[std::size_t(rig.nodes[b].bone)]);
            if (!mesh_a.empty() && !mesh_b.empty() && mesh_a != mesh_b)
                continue;
            float d[3];
            sub3(model[std::size_t(rig.nodes[b].bone)].position, pa, d);
            const float l = length3(d);
            if (l < 1e-3f || l > reach)
                continue;
            if (found < best.size()) {
                best[found++] = {l, b};
            } else {
                auto worst = std::max_element(best.begin(), best.end());
                if (l < worst->first)
                    *worst = {l, b};
            }
        }
        for (std::size_t k = 0; k < found && rig.links.size() < kMaxClothLinks; ++k) {
            const std::uint16_t b = best[k].second;
            const std::uint32_t key = (std::uint32_t(std::min(a, b)) << 16) | std::max(a, b);
            if (!seen.insert(key).second)
                continue;
            ClothLink link;
            link.a = a;
            link.b = b;
            link.rest_length = best[k].first;
            link.min_scale = 0.8f;
            link.max_scale = 1.1f;
            rig.links.push_back(link);
        }
    }
}

void bind_body(const Skeleton& bind, const std::vector<BoneClass>& classes,
               const std::vector<BoneTransform>& model, const std::vector<BoneTransform>* rest,
               const ClothFeModel* fe, float spacing, ClothRig& rig) {
    const std::size_t count = bind.size();
    // Control -> bone, and bone -> control, by name.
    std::vector<int> control_bone, bone_control(count, -1);
    std::vector<std::vector<std::uint16_t>> selections;
    // A description whose per-control arrays disagree is not bound at all.
    if (fe && (fe->masks.size() != fe->controls.size() ||
               fe->radii.size() != fe->controls.size()))
        fe = nullptr;
    if (fe && !fe->empty()) {
        std::unordered_map<std::string_view, int> by_name;
        for (std::size_t i = 0; i < count; ++i)
            by_name.emplace(bind.names[i], int(i));
        control_bone.assign(fe->controls.size(), -1);
        for (std::size_t k = 0; k < fe->controls.size(); ++k) {
            const auto it = by_name.find(fe->controls[k]);
            if (it == by_name.end())
                continue;
            control_bone[k] = it->second;
            if (bone_control[std::size_t(it->second)] < 0)
                bone_control[std::size_t(it->second)] = int(k);
        }
        // Authored shapes on bones this skeleton has.
        for (const FeShape& shape : fe->shapes) {
            const int bone = shape.control < control_bone.size() ? control_bone[shape.control] : -1;
            if (bone < 0 || rig.colliders.size() >= kMaxClothColliders)
                continue;
            ClothCollider c;
            c.bone[0] = c.bone[1] = bone;
            for (int end = 0; end < 2; ++end) {
                c.radius[end] = shape.radius[end];
                for (int i = 0; i < 3; ++i)
                    c.center[end][i] = shape.center[end][i];
            }
            c.mask = shape.mask;
            c.authored = true;
            rig.colliders.push_back(c);
            selections.push_back(shape.nodes);
        }
        // Node masks and radii: a simulated FE node keeps its own; a static
        // FE sheet seam bone stays pinned to its FE goal without colliding;
        // any non-sheet bone FE does not simulate keeps default clearance.
        for (ClothNode& node : rig.nodes) {
            const int k = bone_control[std::size_t(node.bone)];
            node.described = k >= 0;
            if (k < 0)
                continue;
            if (std::uint32_t(k) < fe->static_nodes) {
                if (node.sheet) {
                    node.mode = ClothMode::Pinned;
                    node.mask = 0;
                    node.radius = 0.0f;
                }
                continue;
            }
            node.mask = fe->masks[std::size_t(k)];
            const float radius = fe->radii[std::size_t(k)];
            node.radius = std::isfinite(radius) ? std::clamp(radius, 0.0f, 64.0f) : 0.0f;
        }
    }
    rig.authored_colliders = !rig.colliders.empty();
    // Fitted shapes for the nodes no authored shape was made for.
    bool undescribed = !rig.authored_colliders;
    for (const ClothNode& node : rig.nodes)
        undescribed = undescribed || !node.described;
    if (undescribed)
        fit_colliders(bind, classes, model, rig);
    selections.resize(rig.colliders.size());

    // Sheet goals: each FE offset row of a sheet node whose parent is a body
    // bone, re-expressed from the bind pose so the goal is exact at rest.
    if (fe && !fe->empty()) {
        std::vector<std::vector<std::uint32_t>> rows(fe->controls.size());
        for (std::size_t r = 0; r < fe->offsets.size(); ++r)
            if (fe->offsets[r].child < rows.size() && fe->offsets[r].parent < rows.size())
                rows[fe->offsets[r].child].push_back(std::uint32_t(r));
        for (ClothNode& node : rig.nodes) {
            const int k = bone_control[std::size_t(node.bone)];
            if (!node.sheet || k < 0)
                continue;
            const std::size_t first = rig.drives.size();
            for (std::uint32_t r : rows[std::size_t(k)]) {
                const FeOffset& row = fe->offsets[r];
                const int parent = control_bone[row.parent];
                const int parent_node = parent >= 0 ? rig.node_of[std::size_t(parent)] : -1;
                // Only reject other sheet nodes as drive parents: non-sheet
                // bones (tail_0, coattail_*, coat_*, sleeve_*) are read from
                // the pre-cloth animated FK pose and are valid FE drivers.
                if (parent < 0 || parent == node.bone ||
                    (parent_node >= 0 && rig.nodes[std::size_t(parent_node)].sheet) ||
                    rig.drives.size() - first >= kMaxNodeDrives ||
                    rig.drives.size() >= kMaxClothDrives)
                    continue;
                ClothDrive term;
                term.bone = parent;
                term.alpha = row.alpha < 0.0f ? -1.0f : std::clamp(row.alpha, 0.0f, 1.0f);
                to_frame(model[std::size_t(parent)], model[std::size_t(node.bone)].position,
                         term.offset);
                rig.drives.push_back(term);
            }
            node.drive_first = std::uint16_t(first);
            node.drive_count = std::uint16_t(rig.drives.size() - first);
            // Defense-in-depth: if every surviving term is soft, promote the
            // first term to hard so drive_goal() never blends with un-animated
            // standing bind pose.
            if (node.drive_count > 0 && rig.drives[first].alpha >= 0.0f)
                rig.drives[first].alpha = -1.0f;
            rig.driven_nodes += node.drive_count ? 1u : 0u;
        }
    }

    // Clearance and side of every node against every shape it meets. A node
    // may keep the overlap it has in the bind pose and in the rest pose (the
    // idle the character stands in), so nothing is pushed at rest; its side
    // is where it rests in the bind pose.
    const std::size_t shapes = rig.colliders.size();
    rig.contacts.assign(rig.nodes.size() * shapes, ClothContact{});
    std::vector<float> resting;
    const bool has_rest = rest && rest->size() == count && cloth_goals_on(rig, *rest, resting);
    for (std::size_t c = 0; c < shapes; ++c) {
        const ClothCollider& collider = rig.colliders[c];
        float shape[12], rest_shape[12];
        world_shape(collider, model, shape);
        if (has_rest)
            world_shape(collider, *rest, rest_shape);
        const Quat inverse = quat_conjugate(quat_normalize(model[std::size_t(collider.bone[0])].rotation));
        const Quat rest_inverse =
            has_rest ? quat_conjugate(quat_normalize((*rest)[std::size_t(collider.bone[0])].rotation))
                     : inverse;
        for (std::size_t n = 0; n < rig.nodes.size(); ++n) {
            const ClothNode& node = rig.nodes[n];
            const bool meets = collider.authored
                                   ? node.described && (node.mask & collider.mask) != 0
                                   : !node.described || !rig.authored_colliders;
            if (!meets || node.bone == collider.bone[0] || node.bone == collider.bone[1])
                continue;
            if (!selections[c].empty()) {
                const int k = bone_control[std::size_t(node.bone)];
                if (k < 0 || std::find(selections[c].begin(), selections[c].end(),
                                       std::uint16_t(k)) == selections[c].end())
                    continue;
            }
            ClothContact& contact = rig.contacts[n * shapes + c];
            // Overlap at `p` against `at`, and the unit direction out (in the
            // shape bone's frame); false when p sits on the axis.
            auto measure = [&](const float* p, const float* at, const Quat& to_bone, float& overlap,
                               float side[3]) {
                float center[3], radius = 0.0f, out[3];
                tapered_nearest(p, at, at[3], at + 4, at[7], center, radius);
                sub3(p, center, out);
                const float d = length3(out);
                overlap = std::max(0.0f, radius + node.radius - d);
                if (!(d > 1e-4f))
                    return false;
                for (int i = 0; i < 3; ++i)
                    out[i] /= d;
                quat_rotate(to_bone, out, side);
                return true;
            };
            float overlap = 0.0f;
            const bool sided = measure(model[std::size_t(node.bone)].position, shape, inverse,
                                       contact.slack, contact.side);
            if (has_rest) {
                float rest_side[3];
                const bool rest_sided =
                    measure(&resting[n * 3], rest_shape, rest_inverse, overlap, rest_side);
                contact.slack = std::max(contact.slack, overlap);
                if (!sided && rest_sided)
                    for (int i = 0; i < 3; ++i)
                        contact.side[i] = rest_side[i];
            }
            contact.active = true;
        }
    }

    // Sheet links: authored rods between two sheet nodes, their range widened
    // to hold the bind length; else fitted neighbours.
    auto sheet_node = [&](int bone) {
        const int n = bone >= 0 ? rig.node_of[std::size_t(bone)] : -1;
        return n >= 0 && rig.nodes[std::size_t(n)].sheet ? n : -1;
    };
    if (fe && !fe->empty()) {
        for (const FeRod& rod : fe->rods) {
            if (rig.links.size() >= kMaxClothLinks)
                break;
            if (rod.a >= control_bone.size() || rod.b >= control_bone.size() ||
                !(rod.min_length >= 0.0f && rod.max_length >= rod.min_length &&
                  rod.weight >= 0.0f && rod.weight <= 1.0f))
                continue;
            const int a = sheet_node(control_bone[rod.a]);
            const int b = sheet_node(control_bone[rod.b]);
            if (a < 0 || b < 0 || a == b)
                continue;
            float d[3];
            sub3(model[std::size_t(rig.nodes[std::size_t(b)].bone)].position,
                 model[std::size_t(rig.nodes[std::size_t(a)].bone)].position, d);
            const float bind_length = length3(d);
            if (bind_length < 1e-3f)
                continue;
            ClothLink link;
            link.a = std::uint16_t(a);
            link.b = std::uint16_t(b);
            link.rest_length = bind_length;
            link.min_scale = std::min(rod.min_length / bind_length, 1.0f);
            link.max_scale = std::min(std::max(rod.max_length / bind_length, 1.0f), 8.0f);
            link.weight = rod.weight;
            rig.links.push_back(link);
        }
    }
    rig.authored_links = !rig.links.empty();
    if (!rig.authored_links && rig.sheet_nodes)
        fit_links(bind, model, spacing, rig);

}

}  // namespace

ClothRig build_cloth_rig(const Skeleton& bind, const std::vector<BoneClass>& classes,
                         const std::vector<char>* constrained, const ClothFeModel* fe,
                         const std::vector<BoneTransform>* rest) {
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
    // Promote an un-indexed chain root (e.g. Kelvin's front_tassel_L ->
    // front_tassel_end_L) when its direct child is dynamic; when FE data is
    // present, require the child to be FE-dynamic so rigid static straps
    // (like Dynamo's shoulder straps) stay on FK.
    std::unordered_set<std::string_view> fe_dynamic;
    if (fe && !fe->empty() && fe->static_nodes < fe->controls.size()) {
        for (std::size_t k = fe->static_nodes; k < fe->controls.size(); ++k)
            fe_dynamic.insert(fe->controls[k]);
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!dynamic[i] || sheet[i])
            continue;
        if (fe && !fe->empty() && fe_dynamic.find(bind.names[i]) == fe_dynamic.end())
            continue;
        const int parent = bind.parents[i];
        if (parent >= 0 && !dynamic[std::size_t(parent)] && !blocked(std::size_t(parent)) &&
            cloth_chain_keyword(bind.names[std::size_t(parent)]))
            dynamic[std::size_t(parent)] = 1;
    }

    // 2. Sheet nodes: an anchor body bone (nearest role segment in the bind
    //    pose) and a virtual parent (the nearest node above it).
    std::vector<int> virtual_parent(count, -1), anchor(count, -1);
    float spacing = 4.0f;  // typical sheet node spacing in the bind pose
    std::size_t sheet_count = 0;
    {
        std::vector<int> sheets;
        for (std::size_t i = 0; i < count; ++i)
            if (sheet[i])
                sheets.push_back(int(i));
        sheet_count = sheets.size();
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
            // The nearest node clearly above (at least about 37 degrees up)
            // within the same $cloth_m<id> mesh.
            const std::string_view mesh_n = sheet_mesh_prefix(bind.names[std::size_t(n)]);
            float best_link = link;
            for (int m : sheets) {
                if (m == n)
                    continue;
                const std::string_view mesh_m = sheet_mesh_prefix(bind.names[std::size_t(m)]);
                if (!mesh_n.empty() && !mesh_m.empty() && mesh_n != mesh_m)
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
        // A lone chain bone has nothing to swing (it keeps its FK). A lone
        // node of a cloth sheet still belongs to the coat mesh and needs its
        // FE goal drive, links and body collision so top-seam vertices never
        // stay stranded at bind when the body leans or crouches.
        const bool lone_sheet = sheet[root] && sheet_count >= 2 && tree_nodes == 1;
        if ((!lone_sheet && tree_nodes < 2) || rig.nodes.size() + tree_nodes > kMaxClothNodes ||
            rig.chain_first.size() + tree_chains > kMaxClothChains) {
            if (tree_nodes >= 2 || lone_sheet)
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
        const ClothKind tree_kind = sheet[root] ? ClothKind::Coat : kind_of(bind.names[root]);
        for (std::size_t n = tree_begin; n < rig.nodes.size(); ++n) {
            ClothNode& node = rig.nodes[n];
            node.weight =
                max_depth ? float(depth[std::size_t(node.bone)]) / float(max_depth) : 0.0f;
            node.kind = tree_kind;
            if (node.parent >= 0)
                sub3(model[std::size_t(node.bone)].position,
                     model[std::size_t(rig.nodes[std::size_t(node.parent)].bone)].position,
                     node.rest_dir);
        }
        // The sheet counts as one cloth piece however many columns it has.
        if (!sheet[root])
            ++rig.trees[std::size_t(tree_kind)];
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

    // 6. Body shapes, node masks, sheet links and goals: the model's cloth
    //    description where it has them, else fitted to the skeleton.
    std::vector<BoneTransform> resting;
    if (rest && rest->size() == count &&
        std::all_of(rest->begin(), rest->end(), finite_transform))
        resting = *rest;
    bind_body(bind, classes, model, resting.empty() ? nullptr : &resting, fe, spacing, rig);
    rig.bone_count = count;
    return rig;
}

bool cloth_goals(const ClothRig& rig, const std::vector<BoneTransform>& model,
                 std::vector<float>& out) {
    if (model.size() != rig.bone_count || rig.bone_count == 0)
        return false;
    return cloth_goals_on(rig, model, out);
}

float cloth_depth(const ClothRig& rig, const std::vector<BoneTransform>& model,
                  std::size_t node, std::size_t collider) noexcept {
    if (model.size() != rig.bone_count || node >= rig.nodes.size() ||
        collider >= rig.colliders.size() ||
        rig.contacts.size() != rig.nodes.size() * rig.colliders.size())
        return 0.0f;
    const ClothContact& contact = rig.contact(node, collider);
    if (!contact.active)
        return 0.0f;
    float shape[12];
    world_shape(rig.colliders[collider], model, shape);
    const float* p = model[std::size_t(rig.nodes[node].bone)].position;
    float center[3], radius = 0.0f, out[3];
    tapered_nearest(p, shape, shape[3], shape + 4, shape[7], center, radius);
    sub3(p, center, out);
    return radius + rig.nodes[node].radius - contact.slack - length3(out);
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
    Quat root_rotation{};  // the character's root (model -> world) rotation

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

// Push node n at `p` out of every body shape it meets, never deeper than it
// rests in the bind and rest poses, along the nearest surface normal. A sheet
// node that has crossed to the far half of a shape (from the side its goal,
// or else its bind pose, puts it on) is first carried back along that side,
// square to the axis: a front panel a thigh has swung through slides back
// over the front of the thigh instead of out behind it, and neighbours (whose
// sides agree) move together. Returns whether it moved.
bool push_out(const Solve& solve, std::size_t n, float p[3]) {
    const ClothRig& rig = solve.rig;
    const std::size_t shapes = rig.colliders.size();
    const ClothNode& node = rig.nodes[n];
    bool moved = false;
    for (std::size_t c = 0; c < shapes; ++c) {
        const ClothContact& contact = rig.contacts[n * shapes + c];
        if (!contact.active)
            continue;
        const float* shape = &solve.s.shapes[c * 12];
        const float keep = (node.radius - contact.slack) * solve.scale;
        // The nearest point of the hull and how far inside it p sits.
        auto inside = [&](float center[3], float out[3], float& allowed) {
            float radius = 0.0f;
            tapered_nearest(p, shape, shape[3], shape + 4, shape[7], center, radius);
            allowed = radius + keep;
            sub3(p, center, out);
            return allowed > 1e-3f && length3(out) < allowed;
        };
        float center[3], out[3], allowed = 0.0f;
        if (!inside(center, out, allowed))
            continue;
        moved = true;
        if (node.sheet) {
            // The side it belongs on: where its goal sits when the goal is
            // clear of the shape (neighbours' goals agree, and a hem under a
            // kicked-back calf stays under it), else where it rests in the
            // bind pose, turned with the shape's bone.
            float side[3], axis[3];
            bool goal_clear = false;
            {
                const float* goal = &solve.s.goal[n * 3];
                float goal_center[3], goal_radius = 0.0f;
                tapered_nearest(goal, shape, shape[3], shape + 4, shape[7], goal_center, goal_radius);
                sub3(goal, goal_center, side);
                const float clear = length3(side);
                goal_clear = clear > 1e-4f && clear >= 0.5f * (goal_radius + keep);
                if (!goal_clear) {
                    // A goal buried in the shape: the side most of the
                    // buried panel already sits on, so it lifts over the
                    // shape as one piece instead of splitting around it.
                    const float* exit = solve.s.exits.size() == shapes * 3 ? &solve.s.exits[c * 3] : nullptr;
                    if (exit && length3(exit) > 1e-4f) {
                        side[0] = exit[0];
                        side[1] = exit[1];
                        side[2] = exit[2];
                        goal_clear = true;
                    } else {
                        const Quat frame{shape[8], shape[9], shape[10], shape[11]};
                        quat_rotate(frame, contact.side, side);
                    }
                }
            }
            sub3(shape + 4, shape, axis);
            const float axis_length = length3(axis);
            if (axis_length > 1e-4f) {
                const float axis2 = axis_length * axis_length;
                const float along = dot3(side, axis) / axis2;
                const float out_along = dot3(out, axis) / axis2;
                for (int i = 0; i < 3; ++i) {
                    side[i] -= axis[i] * along;
                    out[i] -= axis[i] * out_along;
                }
            }
            const float side_length = length3(side);
            // Still on its own half of the shape: the surface normal is the
            // shortest way out and keeps neighbours where they are.
            if (goal_clear && side_length > 1e-4f && dot3(out, side) < 0.0f) {
                for (int i = 0; i < 3; ++i)
                    side[i] /= side_length;
                // The step t along `side` that reaches the shell in the plane
                // square to the axis: |out + t side| = allowed.
                const float qs = dot3(out, side);
                const float qq = dot3(out, out);
                const float t = -qs + std::sqrt(std::max(0.0f, qs * qs - qq + allowed * allowed));
                for (int i = 0; i < 3; ++i)
                    p[i] += side[i] * t;
                // The taper or an end cap may leave a sliver: the normal
                // finishes it.
                if (!inside(center, out, allowed))
                    continue;
            } else {
                sub3(p, center, out);
            }
        }
        float l = length3(out);
        if (l < 1e-5f) {
            out[0] = out[1] = 0.0f;
            out[2] = l = 1.0f;
        }
        for (int i = 0; i < 3; ++i)
            p[i] = center[i] + out[i] / l * allowed;
    }
    return moved;
}

// The body shapes in world space for this solve.
void place_shapes(Solve& solve) {
    const auto& colliders = solve.rig.colliders;
    solve.s.shapes.resize(colliders.size() * 12);
    for (std::size_t c = 0; c < colliders.size(); ++c)
        world_shape(colliders[c], solve.s.world, &solve.s.shapes[c * 12]);
}

// The sheet as shown: each simulated node (a driven node simulates around
// its FE goal) pushed out of the body, then a few link sweeps so the
// neighbours of a pushed panel glide along with it (no spike, no tear),
// ending with a push-out and the floor. Reads only the replayed positions and
// the current pose, so a still frame, a frozen drape and a live step all show
// the same, and the simulation never sees the correction.
void drape(Solve& solve) {
    const ClothRig& rig = solve.rig;
    ClothState& s = solve.s;
    const std::size_t count = rig.nodes.size();
    s.drape.resize(count * 3);
    for (std::size_t k = 0; k < count * 3; ++k)
        s.drape[k] = s.position[k];
    if (!rig.sheet_nodes)
        return;
    // Every sheet node the user has not posed, the pinned top row included:
    // only the shown drape moves, never the simulation.
    auto movable = [&](std::size_t n) { return rig.nodes[n].sheet && !s.kinematic[n]; };
    auto q = [&](std::size_t n) { return &s.drape[n * 3]; };
    // Per shape, the summed outward direction (square to its axis) of the
    // sheet nodes inside it whose goals are buried too.
    const std::size_t shapes = rig.colliders.size();
    s.exits.assign(shapes * 3, 0.0f);
    for (std::size_t c = 0; c < shapes; ++c) {
        const float* shape = &s.shapes[c * 12];
        float axis[3];
        sub3(shape + 4, shape, axis);
        const float axis2 = dot3(axis, axis);
        float* exit = &s.exits[c * 3];
        for (std::size_t n = 0; n < count; ++n) {
            const ClothContact& contact = rig.contacts[n * shapes + c];
            if (!contact.active || !movable(n))
                continue;
            const float keep = (rig.nodes[n].radius - contact.slack) * solve.scale;
            float center[3], radius = 0.0f, out[3];
            tapered_nearest(&s.goal[n * 3], shape, shape[3], shape + 4, shape[7], center, radius);
            sub3(&s.goal[n * 3], center, out);
            if (length3(out) >= 0.5f * (radius + keep))
                continue;
            tapered_nearest(q(n), shape, shape[3], shape + 4, shape[7], center, radius);
            sub3(q(n), center, out);
            if (axis2 > 1e-8f) {
                const float along = dot3(out, axis) / axis2;
                for (int i = 0; i < 3; ++i)
                    out[i] -= axis[i] * along;
            }
            const float l = length3(out);
            if (l > 1e-4f && l < radius + keep)
                for (int i = 0; i < 3; ++i)
                    exit[i] += out[i] / l;
        }
    }
    auto collide = [&] {
        if (rig.colliders.empty())
            return;
        for (std::size_t n = 0; n < count; ++n)
            if (movable(n))
                push_out(solve, n, q(n));
    };
    const bool shaped = !rig.colliders.empty() || !rig.links.empty();
    for (int round = 0; shaped && round < kClothDrapePasses; ++round) {
        collide();
        for (int sweep = 0; sweep < kClothLinkPasses; ++sweep) {
            for (const ClothLink& link : rig.links) {
                const bool ma = movable(link.a), mb = movable(link.b);
                if (!ma && !mb)
                    continue;
                const float wa = ma && mb ? link.weight : ma ? 1.0f : 0.0f;
                const float wb = ma && mb ? 1.0f - link.weight : mb ? 1.0f : 0.0f;
                float* a = q(link.a);
                float* b = q(link.b);
                float d[3];
                sub3(b, a, d);
                const float l = length3(d);
                if (l < 1e-5f)
                    continue;
                float goal[3];
                sub3(&s.goal[std::size_t(link.b) * 3], &s.goal[std::size_t(link.a) * 3], goal);
                const float g = length3(goal);
                const float rest = link.rest_length * solve.scale;
                const float target = std::clamp(l, std::min(g, rest) * link.min_scale,
                                                std::max(g, rest) * link.max_scale);
                if (target == l)
                    continue;
                const float k = target / l - 1.0f;
                for (int i = 0; i < 3; ++i) {
                    a[i] -= d[i] * k * wa;
                    b[i] += d[i] * k * wb;
                }
            }
        }
    }
    collide();
    // Never more than kClothMaxPush from the drape before the pass.
    const float limit = kClothMaxPush * solve.scale;
    for (std::size_t n = 0; n < count; ++n) {
        const float* before = solve.p(n);
        float d[3];
        sub3(q(n), before, d);
        const float l = length3(d);
        if (l > limit)
            for (int i = 0; i < 3; ++i)
                q(n)[i] = before[i] + d[i] * (limit / l);
    }
    // Nothing of the sheet under the floor (the top seam of a coat lying on
    // its back included).
    for (std::size_t n = 0; n < count; ++n) {
        if (!movable(n))
            continue;
        const float floor =
            s.floor + std::clamp(rig.nodes[n].radius, kClothFloorClearance, 2.0f) * solve.scale;
        q(n)[2] = std::max(q(n)[2], floor);
    }
}

// The rotation part of `a` (3x3, row-major: a[r * 3 + c]) from a start
// guess `q` (Mueller et al. 2016, "A Robust Method to Extract the Rotational
// Part of Deformations"). A rank-2 matrix (a flat neighbourhood) still fixes
// it; a zero one keeps the guess.
Quat fit_rotation(const float a[9], Quat q, int iterations) noexcept {
    for (int it = 0; it < iterations; ++it) {
        float omega[3] = {0.0f, 0.0f, 0.0f};
        float denominator = 0.0f;
        for (int c = 0; c < 3; ++c) {
            float e[3] = {0.0f, 0.0f, 0.0f}, r[3];
            e[c] = 1.0f;
            quat_rotate(q, e, r);  // column c of R
            const float col[3] = {a[0 * 3 + c], a[1 * 3 + c], a[2 * 3 + c]};
            omega[0] += r[1] * col[2] - r[2] * col[1];
            omega[1] += r[2] * col[0] - r[0] * col[2];
            omega[2] += r[0] * col[1] - r[1] * col[0];
            denominator += dot3(r, col);
        }
        const float scale = 1.0f / (std::abs(denominator) + 1e-9f);
        for (float& w : omega)
            w *= scale;
        const float angle = length3(omega);
        if (!(angle > 1e-7f) || !std::isfinite(angle))
            break;
        const float step = std::min(angle, kPi * 0.5f);
        const float axis[3] = {omega[0] / angle, omega[1] / angle, omega[2] / angle};
        q = quat_normalize(quat_multiply(quat_axis_angle(axis, step), q));
    }
    return q;
}

// Each sheet node's turn as shown: the rotation that best carries its FK
// neighbourhood (its links and tree segment, at the animated pose) onto the
// draped one, so a coat lying down turns its skinned triangles with the
// cloth instead of holding them upright (no folds: neighbours share links).
void sheet_turns(Solve& solve) {
    const ClothRig& rig = solve.rig;
    ClothState& s = solve.s;
    const std::size_t count = rig.nodes.size();
    s.rot_fit.assign(count * 9, 0.0f);
    auto fk = [&](std::size_t n) { return s.world[std::size_t(rig.nodes[n].bone)].position; };
    auto add = [&](std::size_t a, std::size_t b) {
        float r[3], d[3];
        sub3(fk(b), fk(a), r);
        sub3(&s.drape[b * 3], &s.drape[a * 3], d);
        for (std::size_t n : {a, b}) {
            float* m = &s.rot_fit[n * 9];
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 3; ++k)
                    m[i * 3 + k] += d[i] * r[k];
        }
    };
    for (const ClothLink& link : rig.links)
        if (rig.nodes[link.a].sheet && rig.nodes[link.b].sheet)
            add(link.a, link.b);
    for (std::size_t n = 0; n < count; ++n)
        if (rig.nodes[n].sheet && rig.nodes[n].parent >= 0 &&
            rig.nodes[std::size_t(rig.nodes[n].parent)].sheet)
            add(std::size_t(rig.nodes[n].parent), n);
    for (std::size_t n = 0; n < count; ++n) {
        const ClothNode& node = rig.nodes[n];
        if (!node.sheet)
            continue;
        if (s.kinematic[n]) {
            s.turn[n] = Quat{};
            continue;
        }
        // Start from the turn of its own segment (or first child link for a root).
        Quat guess{};
        if (node.parent >= 0) {
            const auto j = std::size_t(node.parent);
            float r[3], d[3];
            sub3(fk(n), fk(j), r);
            sub3(&s.drape[n * 3], &s.drape[j * 3], d);
            guess = rotation_between(r, d);
        } else {
            for (const ClothLink& link : rig.links) {
                if (link.a == n || link.b == n) {
                    const std::size_t other = link.a == n ? link.b : link.a;
                    float r[3], d[3];
                    sub3(fk(other), fk(n), r);
                    sub3(&s.drape[other * 3], &s.drape[n * 3], d);
                    guess = rotation_between(r, d);
                    break;
                }
            }
        }
        s.turn[n] = fit_rotation(&s.rot_fit[n * 9], guess, 24);
    }
    // Two smoothing sweeps over the links: a node's turn moves toward its
    // neighbours' (sign-aligned quaternion average), so a non-rigid patch
    // of the drape turns its triangles gradually, never one node apart.
    std::vector<float>& sum = s.rot_fit;  // reused: 4 per node
    for (int sweep = 0; sweep < 2; ++sweep) {
        sum.assign(count * 4, 0.0f);
        auto gather = [&](std::size_t to, std::size_t from) {
            const Quat& a = s.turn[to];
            const Quat& b = s.turn[from];
            const float sign = (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w) < 0.0f ? -1.0f : 1.0f;
            float* acc = &sum[to * 4];
            acc[0] += sign * b.x;
            acc[1] += sign * b.y;
            acc[2] += sign * b.z;
            acc[3] += sign * b.w;
        };
        for (std::size_t n = 0; n < count; ++n)
            if (rig.nodes[n].sheet && !s.kinematic[n])
                gather(n, n);
        for (const ClothLink& link : rig.links) {
            if (!rig.nodes[link.a].sheet || !rig.nodes[link.b].sheet)
                continue;
            if (!s.kinematic[link.a])
                gather(link.a, link.b);
            if (!s.kinematic[link.b])
                gather(link.b, link.a);
        }
        for (std::size_t n = 0; n < count; ++n) {
            if (!rig.nodes[n].sheet || s.kinematic[n])
                continue;
            const float* acc = &sum[n * 4];
            const Quat q = quat_normalize(Quat{acc[0], acc[1], acc[2], acc[3]});
            if (std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w))
                s.turn[n] = q;
        }
    }
}

// One integration step of h seconds.
void integrate(Solve& solve, const ClothSettings& settings, const ClothEnvironment& env,
               float h) {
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
    // An anatomical tail (settings.tails on): muscle-stiff, well damped and a
    // tight swing, whatever the coat's amounts.
    const float tail_spring =
        kSpringMin + (kSpringMax - kSpringMin) *
                         std::pow(0.75f + 0.25f * std::clamp(settings.stiffness, 0.0f, 1.0f), 1.4f);
    const float tail_decay =
        std::exp(-(kDampingMin + (kDampingMax - kDampingMin) *
                                     (0.8f + 0.2f * std::clamp(settings.damping, 0.0f, 1.0f))) *
                 h);
    const float tail_swing = kClothTailMaxSwingDeg * kPi / 180.0f;
    const double clock = s.clock;
    // The gust: one smooth field over the whole character. Calm air (no
    // wind) gives no force at all.
    const float wind_speed = length3(env.wind);
    float along[3] = {0.0f, 0.0f, 0.0f};
    if (wind_speed > 1e-3f)
        for (int i = 0; i < 3; ++i)
            along[i] = env.wind[i] / wind_speed;
    const float gust_amount = 0.25f * std::clamp(env.gust, 0.0f, 2.5f);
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
        const bool tail = node.kind == ClothKind::Tail;
        const auto j = std::size_t(node.parent);
        float animated[3];
        sub3(solve.t(n), solve.t(j), animated);
        float previous[3] = {p[0], p[1], p[2]};
        // Forces: gravity, the gust (tips catch more), the spring to the
        // node's own animated position (a driven sheet node's FE goal; not
        // the carried rest: a sag must not compound down a long chain, so a
        // coat keeps its authored hang), then damping.
        const float* at = solve.t(n);
        const float wave = float(clock) + dot3(at, along) / kGustWavelength * 2.0f * kPi / kGustSlow;
        const float gust = 0.75f * (1.0f + gust_amount * (0.6f * std::sin(kGustSlow * wave) +
                                                         0.4f * std::sin(kGustFast * wave + 1.3f)));
        const float catch_wind = wind_amount * gust * (0.4f + 0.6f * node.weight) * scale *
                                 (tail ? kTailWindCatch : node.sheet ? kSheetWindCatch : 1.0f);
        // Angular stiffness: a short segment (a bowtie, a 2 u bang) gets a
        // stronger spring so the same sag never turns it further than a long
        // one would turn.
        float spring = (tail ? tail_spring : spring_base) * (1.0f - 0.45f * node.weight) *
                       std::max(1.0f, kAngularLength * scale / length);
        // A driven sheet segment the body has lifted toward the horizontal
        // (or above it) from its bind hang, as lying down or a high kick
        // does, holds its goal loosely so gravity drapes it down over the
        // body and onto the floor; standing, walking and running it keeps
        // the authored hang.
        if (node.sheet && node.drive_count) {
            // Compare world vertical direction against the upright bind hang
            // (`node.rest_dir[2]` unrotated, so pitching the root object also
            // loosens the coat to drape onto the floor).
            const float lb = length3(node.rest_dir), la = length3(animated);
            if (lb > 1e-4f && la > 1e-4f) {
                const float lift = animated[2] / la - node.rest_dir[2] / lb;  // + : raised
                const float u = std::clamp((0.8f - lift) / 0.45f, 0.0f, 1.0f);
                spring *= kClothDrapeSpring + (1.0f - kClothDrapeSpring) * u * u * (3.0f - 2.0f * u);
            }
        }
        const float node_decay = tail ? tail_decay : decay;
        for (int i = 0; i < 3; ++i) {
            float a = env.wind[i] * catch_wind + spring * (at[i] - p[i]);
            if (i == 2)
                a -= gravity;
            v[i] = v[i] * node_decay + a * h;
            p[i] += v[i] * h;
        }
        // Swing clamp around the carried rest direction and the rigid length,
        // alternated with the body keep-out (never deeper into a shape than
        // the bind pose sits) so the node ends on its segment and out of the
        // body.
        auto project = [&] {
            float dir[3];
            sub3(p, solve.p(j), dir);
            if (length3(dir) < 1e-5f)
                for (int i = 0; i < 3; ++i)
                    dir[i] = offset[i];
            // Relative to the parent's turn (no kinks) and to the animated
            // direction itself (a chain never wraps around its anchor).
            const float swing = tail ? tail_swing : max_swing;
            clamp_swing(offset, dir, swing);
            clamp_swing(animated, dir, swing);
            const float l = length3(dir);
            for (int i = 0; i < 3; ++i)
                p[i] = solve.p(j)[i] + dir[i] / l * length;
        };
        project();
        for (int pass = 0; pass < 4 && !node.drive_count && push_out(solve, n, p); ++pass)
            project();
        // The floor: a coat lying down rests on it instead of sinking through.
        // A chain ends on its segment (never stretched); a sheet node may
        // finish on the floor and its links settle it in the drape pass.
        const float floor = s.floor + std::clamp(node.radius, kClothFloorClearance, 2.0f) * scale;
        for (int pass = 0; pass < 3 && p[2] < floor; ++pass) {
            p[2] = floor;
            project();
        }
        if (node.sheet && p[2] < floor)
            p[2] = floor;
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
            // its FK result: manual posing always wins. So does a tail while
            // tail physics is off.
            bool kinematic = node.parent >= 0 && s.kinematic[std::size_t(node.parent)];
            if (!kinematic && node.kind == ClothKind::Tail && !settings.tails)
                kinematic = true;
            if (!kinematic && step.pose)
                kinematic = step.pose->find(node.key) != nullptr;
            s.kinematic[n] = kinematic ? 1 : 0;
        }
        if (rig.contacts.size() != count * rig.colliders.size()) {
            state.reset();
            return false;
        }
        // What each node shows at rest: a driven sheet node's FE goal (the
        // coat follows the thighs, pelvis and spine it hangs from; exact in
        // the bind pose), else its FK position. The simulation follows it, so
        // gravity, the body and the floor drape a coat around the body as it
        // is posed (lying down, the coat falls off the thighs to the floor)
        // rather than around the sheet's own unposed FK.
        s.goal.assign(s.target.begin(), s.target.end());
        for (std::size_t n = 0; rig.driven_nodes && n < count; ++n)
            if (rig.nodes[n].drive_count && !s.kinematic[n]) {
                drive_goal(rig, n, s.world, &s.goal[n * 3]);
                for (int i = 0; i < 3; ++i)
                    s.target[n * 3 + i] = s.goal[n * 3 + i];
            }
        // The floor: the character's ground (its root), or its lowest body
        // bone when a pose sinks below it.
        {
            float lowest = base.position[2];
            for (std::size_t i = 0; i < model.size(); ++i)
                if (rig.node_of[i] < 0 && rig.carry[i] < 0)
                    lowest = std::min(lowest, s.world[i].position[2]);
            s.floor = lowest;
        }
        Solve solve{rig, s, std::clamp(base.scale, 0.05f, 20.0f), base.rotation};
        place_shapes(solve);
        s.exits.clear();

        // Snap to rest (then settle) on the first solve, a cut or a teleport.
        float jump[3];
        sub3(base.position, s.root, jump);
        const bool snap = !s.valid || step.cut || length3(jump) > kClothTeleport;
        for (int i = 0; i < 3; ++i)
            s.root[i] = base.position[i];
        if (snap) {
            // A cut restarts the gust clock, so the wind phase of each export
            // pass starts from the same instant.
            s.clock = 0.0;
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
                    integrate(solve, settings, environment, kClothSubstep);
            }
            s.valid = true;
            ++s.snaps;
        } else if (!settings.freeze) {
            const float dt = std::clamp(step.dt, 0.0f, kClothMaxStep);
            if (dt > 0.0f) {
                // A driven sheet node rides its goal's move since the last
                // solve (the limbs and spine it hangs from carry it, as
                // skinning would) less the root's travel, which stays
                // inertia: gravity, wind and the character's own travel
                // drape it, a striding thigh never tears it.
                if (s.last_target.size() == count * 3)
                    for (std::size_t n = 0; n < count; ++n) {
                        if (!rig.nodes[n].drive_count || s.kinematic[n])
                            continue;
                        for (int i = 0; i < 3; ++i)
                            s.position[n * 3 + i] +=
                                s.target[n * 3 + i] - s.last_target[n * 3 + i] - jump[i];
                    }
                const int steps = std::max(1, int(std::ceil(dt / kClothSubstep - 1e-4f)));
                for (int k = 0; k < steps; ++k)
                    integrate(solve, settings, environment, dt / float(steps));
            }
        }
        s.last_target.assign(s.target.begin(), s.target.end());
        // The output always comes from the held swings, so a still frame, a
        // frozen drape and a fresh step all write the same way.
        replay(solve);
        drape(solve);
        if (rig.sheet_nodes)
            sheet_turns(solve);
        if (settings.freeze)
            s.settled = true;

        // Write back into the world scratch: carried descendants first (they
        // read their carrier's animated world transform), then the nodes,
        // then everything that moved back to model space. `model` changes
        // only once every result is finite.
        std::vector<BoneTransform>& world = s.world;
        for (std::size_t i = 0; i < model.size(); ++i) {
            const int carried = rig.carry[i];
            if (carried < 0 || s.kinematic[std::size_t(carried)])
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
                out.position[i] = s.drape[n * 3 + i];
            // Chains (hair, ties) turn with their swing; a sheet node with
            // the fit of its neighbourhood (sheet_turns), which neighbours
            // share, so the coat's skinned triangles turn with the drape and
            // never fold.
            out.rotation = quat_normalize(quat_multiply(s.turn[n], s.rest_rot[n]));
            out.scale = s.rest_scale[n];
        }
        // What the pass writes: every simulated node and carried bone, never
        // a kinematic one (posed by hand, or a tail with tail physics off),
        // which keeps its FK transform bit for bit.
        auto writes = [&](std::size_t i) {
            const int n = rig.node_of[i] >= 0 ? rig.node_of[i] : rig.carry[i];
            return n >= 0 && !s.kinematic[std::size_t(n)];
        };
        const BoneTransform inverse_root = inverse_transform(base);
        for (std::size_t i = 0; i < model.size(); ++i) {
            if (!writes(i))
                continue;
            world[i] = concat(inverse_root, world[i]);
            if (!finite_transform(world[i])) {
                state.reset();
                return false;
            }
        }
        for (std::size_t i = 0; i < model.size(); ++i)
            if (writes(i))
                model[i] = world[i];
        return true;
    } catch (...) {
        state.reset();
        return false;
    }
}

// ----- Source 2 cloth description ----------------------------------------------------

namespace {

namespace s2 = dolly::source2;

constexpr float kFeLargest = 1e5f;  // any length or offset beyond this is corrupt

bool fe_float(const s2::Kv3& v, float& out) noexcept {
    const double d = v.number(std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(d) || std::abs(d) > kFeLargest)
        return false;
    out = float(d);
    return true;
}

bool fe_index(const s2::Kv3& v, std::size_t count, std::uint16_t& out) noexcept {
    if (v.type != s2::Kv3::Type::Int && v.type != s2::Kv3::Type::UInt)
        return false;
    const std::int64_t i = v.integer(-1);
    if (i < 0 || std::uint64_t(i) >= count)
        return false;
    out = std::uint16_t(i);
    return true;
}

// A vSphere row: x, y, z, radius.
bool fe_sphere(const s2::Kv3& v, float center[3], float& radius) noexcept {
    if (v.type != s2::Kv3::Type::Array || v.arr.size() != 4)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!fe_float(v.arr[std::size_t(i)], center[i]))
            return false;
    return fe_float(v.arr[3], radius) && radius >= 0.0f && radius <= 1000.0f;
}

const s2::Kv3& fe_array(const s2::Kv3& fe, const char* key, std::size_t limit) {
    const s2::Kv3& v = fe[key];
    if (v.is_null())
        return v;
    if (v.type != s2::Kv3::Type::Array)
        throw std::runtime_error(std::string(key) + " is not an array");
    if (v.arr.size() > limit)
        throw std::runtime_error(std::string(key) + " is too large");
    return v;
}

// The simulated nodes a vertex-map collider selects (nodes whose byte in the
// map is non-zero); empty when the map is missing or unreadable, which leaves
// the shape on its collision mask.
std::vector<std::uint16_t> fe_vertex_map(const s2::Kv3& fe, std::int64_t index, std::size_t count,
                                         std::size_t first_dynamic) {
    std::vector<std::uint16_t> out;
    const s2::Kv3& maps = fe["m_VertexMaps"];
    const s2::Kv3& values = fe["m_VertexMapValues"];
    if (maps.type != s2::Kv3::Type::Array || values.type != s2::Kv3::Type::Array || index < 0 ||
        std::size_t(index) >= maps.arr.size())
        return out;
    const s2::Kv3& map = maps.arr[std::size_t(index)];
    const std::int64_t base = map["nVertexBase"].integer(-1);
    const std::int64_t length = map["nVertexCount"].integer(-1);
    const std::int64_t offset = map["nMapOffset"].integer(-1);
    if (base < 0 || length < 0 || offset < 0 || std::uint64_t(base) > count ||
        std::uint64_t(length) > count - std::uint64_t(base) ||
        std::uint64_t(offset) > values.arr.size() ||
        std::uint64_t(length) > values.arr.size() - std::uint64_t(offset))
        return out;
    for (std::int64_t j = 0; j < length; ++j) {
        const std::size_t node = std::size_t(base + j);
        if (node >= first_dynamic && values.arr[std::size_t(offset + j)].integer(0) > 0)
            out.push_back(std::uint16_t(node));
    }
    return out;
}

void read_fe(const s2::Kv3& fe, ClothFeModel& out) {
    const s2::Kv3& names = fe_array(fe, "m_CtrlName", kMaxFeControls);
    if (names.arr.empty())
        return;  // no cloth
    ClothFeModel result;
    for (const s2::Kv3& name : names.arr) {
        if (name.type != s2::Kv3::Type::String)
            throw std::runtime_error("FE control name is not a string");
        result.controls.push_back(name.s.substr(0, 128));
    }
    const std::size_t count = result.controls.size();
    const s2::Kv3& declared = fe["m_nNodeCount"];
    if (!declared.is_null() && declared.integer(-1) != std::int64_t(count))
        throw std::runtime_error("FE node count differs from its control names");
    const std::int64_t fixed = fe["m_nStaticNodes"].integer(0);
    if (fixed < 0 || std::size_t(fixed) > count)
        throw std::runtime_error("FE static node count out of range");
    result.static_nodes = std::uint32_t(fixed);
    const std::size_t dynamic = count - std::size_t(fixed);

    // Per node: tree collision mask and collision radius (simulated nodes).
    result.masks.assign(count, 0);
    result.radii.assign(count, 0.0f);
    const s2::Kv3& masks = fe_array(fe, "m_TreeCollisionMasks", 2 * kMaxFeControls);
    for (std::size_t k = 0; k < dynamic; ++k) {
        std::int64_t mask = 0xFFFF;
        if (k < masks.arr.size())
            mask = masks.arr[k].integer(0xFFFF);
        result.masks[std::size_t(fixed) + k] = std::uint16_t(std::clamp<std::int64_t>(mask, 0, 0xFFFF));
    }
    const s2::Kv3& radii = fe_array(fe, "m_NodeCollisionRadii", kMaxFeControls);
    const std::size_t radius_base = radii.arr.size() == count ? 0 : std::size_t(fixed);
    if (radii.arr.size() == count || radii.arr.size() == dynamic) {
        for (std::size_t k = 0; k < radii.arr.size(); ++k) {
            float r = 0.0f;
            if (fe_float(radii.arr[k], r))
                result.radii[radius_base + k] = std::clamp(r, 0.0f, 64.0f);
        }
    }

    // Body shapes on controls: tapered capsules and spheres. Boxes and planes
    // are counted, not used.
    for (const char* key : {"m_TaperedCapsuleRigids", "m_SphereRigids"}) {
        const bool capsule = std::string_view(key) == "m_TaperedCapsuleRigids";
        for (const s2::Kv3& row : fe_array(fe, key, 4096).arr) {
            FeShape shape;
            shape.capsule = capsule;
            const s2::Kv3& spheres = row["vSphere"];
            bool ok = fe_index(row["nNode"], count, shape.control);
            if (ok && capsule) {
                ok = spheres.type == s2::Kv3::Type::Array && spheres.arr.size() == 2 &&
                     fe_sphere(spheres.arr[0], shape.center[0], shape.radius[0]) &&
                     fe_sphere(spheres.arr[1], shape.center[1], shape.radius[1]);
            } else if (ok) {
                ok = fe_sphere(spheres, shape.center[0], shape.radius[0]);
                for (int i = 0; i < 3; ++i)
                    shape.center[1][i] = shape.center[0][i];
                shape.radius[1] = shape.radius[0];
            }
            if (!ok || result.shapes.size() >= kMaxClothColliders) {
                ++result.skipped;
                continue;
            }
            shape.mask = std::uint16_t(std::clamp<std::int64_t>(row["nCollisionMask"].integer(0xFFFF), 0, 0xFFFF));
            const std::int64_t map = row["nVertexMapIndex"].integer(0xFFFF);
            if (map != 0xFFFF)
                shape.nodes = fe_vertex_map(fe, map, count, std::size_t(fixed));
            result.shapes.push_back(std::move(shape));
        }
    }
    result.skipped += std::uint32_t(fe_array(fe, "m_BoxRigids", 4096).arr.size() +
                                    fe_array(fe, "m_CollisionPlanes", 4096).arr.size());

    // Rods: a length range between two nodes.
    for (const s2::Kv3& row : fe_array(fe, "m_Rods", kMaxFeRods).arr) {
        FeRod rod;
        const s2::Kv3& ends = row["nNode"];
        const bool ok = ends.type == s2::Kv3::Type::Array && ends.arr.size() == 2 &&
                        fe_index(ends.arr[0], count, rod.a) && fe_index(ends.arr[1], count, rod.b) &&
                        fe_float(row["flMinDist"], rod.min_length) &&
                        fe_float(row["flMaxDist"], rod.max_length) &&
                        fe_float(row["flWeight0"], rod.weight) && rod.min_length >= 0.0f &&
                        rod.max_length >= rod.min_length && rod.weight >= 0.0f && rod.weight <= 1.0f;
        if (!ok) {
            ++result.skipped;
            continue;
        }
        result.rods.push_back(rod);
    }

    // Control offsets: hard rows (m_CtrlOffsets) then soft blends.
    for (const char* key : {"m_CtrlOffsets", "m_CtrlSoftOffsets"}) {
        const bool soft = std::string_view(key) == "m_CtrlSoftOffsets";
        for (const s2::Kv3& row : fe_array(fe, key, kMaxFeOffsets).arr) {
            FeOffset offset;
            bool ok = fe_index(row["nCtrlParent"], count, offset.parent) &&
                      fe_index(row["nCtrlChild"], count, offset.child) &&
                      offset.parent != offset.child;
            if (ok && soft)
                ok = fe_float(row["flAlpha"], offset.alpha) && offset.alpha >= 0.0f &&
                     offset.alpha <= 1.0f;
            if (!ok || result.offsets.size() >= kMaxFeOffsets) {
                ++result.skipped;
                continue;
            }
            result.offsets.push_back(offset);
        }
    }
    out = std::move(result);
}

// Members of a physics aggregate the drape never reads.
const std::vector<std::string>& physics_skip() {
    static const std::vector<std::string> kSkip = {
        "m_parts", "m_joints", "m_bindPose", "m_shapeMarkups", "m_constraints2",
        "m_collisionAttributes", "m_surfacePropertyHashes", "m_debugPartNames", "m_CtrlHash",
        "m_InitPose", "m_NodeBases", "m_SimdNodeBases", "m_SimdRods", "m_SimdRodsAnim",
        "m_SimdQuads", "m_SimdTris", "m_Quads", "m_Twists", "m_HingeLimits", "m_KelagerBends",
        "m_NodeIntegrator", "m_DynNodeFriction", "m_NodeInvMasses", "m_WorldCollisionNodes",
        "m_TreeParents", "m_TreeChildren", "m_AntiTunnelProbes", "m_Ropes", "m_FreeNodes"};
    return kSkip;
}

}  // namespace

bool load_cloth_fe(const std::uint8_t* data, std::size_t size, ClothFeModel& out,
                   std::string* error, const ClothResourceReader* reader) {
    try {
        if (!data || size < 16)
            throw std::runtime_error("empty model resource");
        s2::CompiledResource resource(std::vector<std::uint8_t>(data, data + size));
        s2::Kv3Doc doc;
        if (const s2::ResourceBlock* physics = resource.find_block("PHYS")) {
            doc = resource.decode_kv3_block(*physics, false, &physics_skip());
        } else {
            // A model whose physics lives in its own resource.
            const s2::ResourceBlock* block = resource.find_block("DATA");
            if (!block)
                throw std::runtime_error("model has no DATA block");
            static const std::vector<std::string> kSkipModel = {
                "m_refMeshes", "m_refAnimGroups", "m_refSequenceGroups", "m_meshGroups",
                "m_materialGroups", "m_remappingTable", "m_remappingTableStarts",
                "m_boneFlexDrivers", "m_refLODGroupMasks", "m_refMeshGroupMasks",
                "m_refPhysGroupMasks", "m_lodGroupSwitchDistances", "m_modelSkeleton",
                "m_modelInfo", "m_attachments", "m_AnimatedMaterialAttributes"};
            const s2::Kv3Doc model = resource.decode_kv3_block(*block, false, &kSkipModel);
            const s2::Kv3& refs = model.root["m_refPhysicsData"];
            std::string path = refs.type == s2::Kv3::Type::Array && !refs.arr.empty()
                                   ? refs.arr[0].str()
                                   : std::string();
            if (path.empty() || !reader || !*reader) {
                out = ClothFeModel{};
                return true;
            }
            if (path.size() < 2 || path.compare(path.size() - 2, 2, "_c") != 0)
                path += "_c";
            std::vector<std::uint8_t> bytes;
            if (!(*reader)(path, bytes))
                throw std::runtime_error("referenced physics could not be read: " + path);
            s2::CompiledResource referenced(std::move(bytes));
            const s2::ResourceBlock* data_block = referenced.find_block("DATA");
            if (!data_block)
                throw std::runtime_error("referenced physics has no DATA block");
            doc = referenced.decode_kv3_block(*data_block, false, &physics_skip());
        }
        const s2::Kv3& fe = doc.root["m_pFeModel"];
        ClothFeModel result;
        if (fe.type == s2::Kv3::Type::Object)
            read_fe(fe, result);
        else if (!fe.is_null())
            throw std::runtime_error("m_pFeModel is not an object");
        out = std::move(result);
        return true;
    } catch (const std::exception& e) {
        if (error)
            *error = e.what();
    } catch (...) {
        if (error)
            *error = "cloth description could not be read";
    }
    return false;
}

}  // namespace dolly::rig
