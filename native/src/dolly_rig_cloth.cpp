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
constexpr float kGravity = 700.0f;
constexpr float kWindGain = 1.6f;
constexpr float kSpringMin = 25.0f;
constexpr float kSpringMax = 900.0f;
constexpr float kDampingMin = 1.5f;
constexpr float kDampingMax = 16.0f;
constexpr float kSettledSpeed = 0.05f;
// A heavy coat sheet catches less of the wind than a ribbon or a lock of
// hair; a tail barely any.
constexpr float kSheetWindCatch = 0.6f;
constexpr float kTailWindCatch = 0.2f;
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

struct Tokens {
    std::array<std::string, 12> words;
    std::size_t count = 0;
    bool indexed = false;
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

constexpr std::string_view kPrefix[] = {
    "hair",   "ponytail", "braid",    "bang",     "tress",        "scarf",  "shawl",    "cape",
    "cloak",  "coat",     "skirt",    "apron",    "ribbon",       "tassel", "tassle",   "belt",
    "strap",  "earring",  "earing",   "sleeve",   "feather",      "flap",   "cloth",    "dishcloth",
    "rope",   "sash",     "dangle",   "dangly",   "necklace",     "bookmark", "wrap",   "fur",
    "collar", "shoulderflap"};
constexpr std::string_view kAnywhere[] = {"chain", "tie", "tail"};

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
              "dishcloth", "jacket"})
            if (starts(w, coat))
                return ClothKind::Coat;
    }
    for (std::size_t i = 0; i < t.count; ++i) {
        const std::string& w = t.words[i];
        for (std::string_view acc :
             {"belt", "ribbon", "tie", "strap", "tassel", "tassle", "chain", "rope", "earring",
              "earing"})
            if (starts(w, acc))
                return ClothKind::Chain;
    }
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

void apply_frame(const BoneTransform& t, const float local[3], float out[3]) noexcept {
    float turned[3];
    quat_rotate(t.rotation, local, turned);
    for (int i = 0; i < 3; ++i)
        out[i] = t.position[i] + t.scale * turned[i];
}

void to_frame(const BoneTransform& t, const float p[3], float out[3]) noexcept {
    float d[3];
    sub3(p, t.position, d);
    quat_rotate(quat_conjugate(quat_normalize(t.rotation)), d, out);
    const float scale = t.scale > 1e-6f ? t.scale : 1.0f;
    for (int i = 0; i < 3; ++i)
        out[i] /= scale;
}

}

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
    const float slope = (rb - ra) / length;
    const float t = std::clamp((axial + slope * length3(radial)) / length, 0.0f, 1.0f);
    for (int i = 0; i < 3; ++i)
        center[i] = a[i] + ab[i] * t;
    radius = ra + (rb - ra) * t;
}

namespace {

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
        c.bone[0] = a;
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
    std::vector<int> control_bone, bone_control(count, -1);
    std::vector<std::vector<std::uint16_t>> selections;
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
        for (const FeTaperedCapsuleStretch& stretch : fe->tapered_capsule_stretches) {
            if (rig.colliders.size() >= kMaxClothColliders)
                break;
            const int b0 = stretch.node[0] < control_bone.size() ? control_bone[stretch.node[0]] : -1;
            const int b1 = stretch.node[1] < control_bone.size() ? control_bone[stretch.node[1]] : -1;
            if (b0 < 0 || b1 < 0)
                continue;
            ClothCollider c;
            c.bone[0] = b0;
            c.bone[1] = b1;
            c.radius[0] = stretch.radius[0];
            c.radius[1] = stretch.radius[1];
            c.mask = stretch.mask;
            c.authored = true;
            rig.colliders.push_back(c);
            selections.emplace_back();
        }
        for (const FeSdfRigid& sdf : fe->sdf_rigids) {
            const int bone = sdf.control < control_bone.size() ? control_bone[sdf.control] : -1;
            if (bone < 0 || sdf.width < 2 || sdf.height < 2 || sdf.depth < 2)
                continue;
            const std::size_t expected =
                std::size_t(sdf.width) * std::size_t(sdf.height) * std::size_t(sdf.depth);
            if (sdf.distances.size() != expected)
                continue;
            ClothSdfCollider col;
            col.bone = bone;
            col.mask = sdf.mask;
            for (int i = 0; i < 3; ++i) {
                col.local_min[i] = sdf.local_min[i];
                col.local_max[i] = sdf.local_max[i];
            }
            col.bounciness = sdf.bounciness;
            col.width = sdf.width;
            col.height = sdf.height;
            col.depth = sdf.depth;
            col.distances = sdf.distances;
            for (std::uint16_t ctrl : sdf.nodes) {
                const int b = ctrl < control_bone.size() ? control_bone[ctrl] : -1;
                const int n = b >= 0 ? rig.node_of[std::size_t(b)] : -1;
                if (n >= 0)
                    col.allowed_nodes.push_back(std::uint16_t(n));
            }
            rig.sdf_colliders.push_back(std::move(col));
        }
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
            if (node.drive_count > 0 && rig.drives[first].alpha >= 0.0f)
                rig.drives[first].alpha = -1.0f;
            rig.driven_nodes += node.drive_count ? 1u : 0u;
        }
    }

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

    // Bind extended FeModel data: stray radii, stray boxes, self-collision layers,
    // wind bases, authored physics scalars, and jiggle bones.
    if (fe && !fe->empty()) {
        rig.physics.has_gravity_scale = fe->has_default_gravity_scale;
        rig.physics.gravity_scale = fe->default_gravity_scale;
        rig.physics.has_windage = fe->has_windage;
        rig.physics.windage = fe->windage;
        rig.physics.has_wind_drag = fe->has_wind_drag;
        rig.physics.wind_drag = fe->wind_drag;
        rig.physics.has_vel_air_drag = fe->has_default_vel_air_drag;
        rig.physics.vel_air_drag = fe->default_vel_air_drag;
        rig.physics.has_exp_air_drag = fe->has_default_exp_air_drag;
        rig.physics.exp_air_drag = fe->default_exp_air_drag;

        auto ctrl_to_node = [&](std::uint16_t ctrl) -> int {
            if (ctrl >= control_bone.size())
                return -1;
            const int b = control_bone[ctrl];
            return b >= 0 ? rig.node_of[std::size_t(b)] : -1;
        };

        for (const FeAnimStrayRadius& sr : fe->anim_stray_radii) {
            const int n0 = ctrl_to_node(sr.node[0]);
            if (n0 < 0 || !(sr.max_dist >= 0.0f) || !std::isfinite(sr.max_dist))
                continue;
            ClothStrayRadius out_sr;
            out_sr.node = std::uint16_t(n0);
            out_sr.ref_node = ctrl_to_node(sr.node[1]);
            out_sr.ref_bone = sr.node[1] < control_bone.size() ? control_bone[sr.node[1]] : -1;
            out_sr.max_dist = sr.max_dist;
            out_sr.relaxation = std::clamp(sr.relaxation, 0.0f, 1.0f);
            rig.stray_radii.push_back(out_sr);
        }

        for (const FeNodeStrayBox& sb : fe->node_stray_boxes) {
            const int n0 = ctrl_to_node(sb.node[0]);
            if (n0 < 0)
                continue;
            ClothStrayBox out_sb;
            out_sb.node = std::uint16_t(n0);
            out_sb.ref_node = ctrl_to_node(sb.node[1]);
            out_sb.ref_bone = sb.node[1] < control_bone.size() ? control_bone[sb.node[1]] : -1;
            for (int i = 0; i < 3; ++i) {
                out_sb.min_v[i] = std::min(sb.min_v[i], sb.max_v[i]);
                out_sb.max_v[i] = std::max(sb.min_v[i], sb.max_v[i]);
            }
            out_sb.flags = sb.flags;
            rig.stray_boxes.push_back(out_sb);
        }

        for (const FeSelfCollisionLayer& layer : fe->self_collision_layers) {
            ClothSelfCollisionLayer out_layer;
            out_layer.parent_reaction = std::clamp(layer.parent_reaction, 0.0f, 1.0f);
            out_layer.flags = layer.flags;
            for (std::uint16_t ctrl : layer.nodes) {
                const int n = ctrl_to_node(ctrl);
                if (n >= 0)
                    out_layer.nodes.push_back(std::uint16_t(n));
            }
            if (out_layer.nodes.size() >= 2)
                rig.self_collision_layers.push_back(std::move(out_layer));
        }

        if (!fe->dyn_node_wind_bases.empty() && !rig.nodes.empty()) {
            rig.wind_bases.assign(rig.nodes.size(), ClothWindBasis{});
            for (std::size_t n = 0; n < rig.nodes.size(); ++n) {
                const int k = bone_control[std::size_t(rig.nodes[n].bone)];
                if (k < 0 || std::uint32_t(k) < fe->static_nodes)
                    continue;
                const std::size_t dyn_idx = std::size_t(k) - std::size_t(fe->static_nodes);
                if (dyn_idx >= fe->dyn_node_wind_bases.size())
                    continue;
                const FeWindBase& wb = fe->dyn_node_wind_bases[dyn_idx];
                auto resolve_bone = [&](std::uint16_t ctrl) -> int {
                    return ctrl < control_bone.size() ? control_bone[ctrl] : -1;
                };
                ClothWindBasis basis;
                basis.x0 = resolve_bone(wb.x0);
                basis.x1 = resolve_bone(wb.x1);
                basis.y0 = resolve_bone(wb.y0);
                basis.y1 = resolve_bone(wb.y1);
                basis.valid = basis.x0 >= 0 && basis.x1 >= 0 && basis.y0 >= 0 && basis.y1 >= 0 &&
                              basis.x0 != basis.x1 && basis.y0 != basis.y1;
                rig.wind_bases[n] = basis;
            }
        }

        // Build MIT VRF JiggleBoneSolver entries sorted by skeleton bone index
        // so parents always precede children, plus rigid collider shapes.
        if (!fe->jiggle_bones.empty()) {
            struct Candidate {
                int source_index = 0;
                int parent_source_index = -1;
                int bone = -1;
                FeJiggleBone jiggle{};
            };
            std::vector<Candidate> candidates;
            candidates.reserve(fe->jiggle_bones.size());
            for (std::size_t i = 0; i < fe->jiggle_bones.size(); ++i) {
                const FeIndexedJiggleBone& idx_jb = fe->jiggle_bones[i];
                if (idx_jb.node < 0 || std::size_t(idx_jb.node) >= control_bone.size())
                    continue;
                const int b = control_bone[std::size_t(idx_jb.node)];
                if (b < 0)
                    continue;
                candidates.push_back(Candidate{int(i), idx_jb.jiggle_parent, b, idx_jb.jiggle});
            }
            std::sort(candidates.begin(), candidates.end(),
                      [](const Candidate& a, const Candidate& b) { return a.bone < b.bone; });
            std::unordered_map<int, int> sorted_idx;
            for (std::size_t i = 0; i < candidates.size(); ++i)
                sorted_idx[candidates[i].source_index] = int(i);

            std::vector<std::vector<int>> skel_children(count);
            for (std::size_t i = 0; i < count; ++i)
                if (bind.parents[i] >= 0 && std::size_t(bind.parents[i]) < count)
                    skel_children[std::size_t(bind.parents[i])].push_back(int(i));

            bool any_collision = false;
            rig.jiggle_entries.reserve(candidates.size());
            for (std::size_t i = 0; i < candidates.size(); ++i) {
                const Candidate& c = candidates[i];
                int parent_idx = -1;
                const auto it = sorted_idx.find(c.parent_source_index);
                if (it != sorted_idx.end() && it->second < int(i))
                    parent_idx = it->second;
                ClothJiggleEntry entry;
                entry.bone = c.bone;
                entry.parent = parent_idx;
                entry.jiggle = c.jiggle;
                // Collect descendants breadth-first (matching BoneConstraintSolver.GetDescendants).
                std::vector<int> queue = skel_children[std::size_t(c.bone)];
                for (std::size_t q = 0; q < queue.size(); ++q) {
                    const int d = queue[q];
                    entry.descendants.push_back(d);
                    for (int ch : skel_children[std::size_t(d)])
                        queue.push_back(ch);
                }
                if ((c.jiggle.flags & kJiggleCollision) != 0)
                    any_collision = true;
                rig.jiggle_entries.push_back(std::move(entry));
            }
            if (any_collision) {
                for (const FeShape& shape : fe->shapes) {
                    const int b =
                        shape.control < control_bone.size() ? control_bone[shape.control] : -1;
                    if (b < 0)
                        continue;
                    ClothJiggleCollider jc;
                    jc.bone = b;
                    for (int k = 0; k < 3; ++k) {
                        jc.start[k] = shape.center[0][k];
                        jc.end[k] = shape.center[1][k];
                    }
                    jc.start[3] = shape.radius[0];
                    jc.end[3] = shape.radius[1];
                    jc.collision_mask = std::int32_t(shape.mask);
                    rig.jiggle_colliders.push_back(jc);
                }
            }
        }
    }

}

}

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

    std::vector<int> virtual_parent(count, -1), anchor(count, -1);
    float spacing = 4.0f;
    std::size_t sheet_count = 0;
    {
        std::vector<int> sheets;
        for (std::size_t i = 0; i < count; ++i)
            if (sheet[i])
                sheets.push_back(int(i));
        sheet_count = sheets.size();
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
        for (int n : sheets)
            if (anchor[std::size_t(n)] < 0)
                dynamic[std::size_t(n)] = 0;
    }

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
        if (!sheet[root])
            ++rig.trees[std::size_t(tree_kind)];
    }
    for (const auto& node : rig.nodes)
        rig.sheet_nodes += node.sheet ? 1u : 0u;
    if (rig.sheet_nodes)
        ++rig.trees[std::size_t(ClothKind::Coat)];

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

constexpr float kAngularLength = 8.0f;
constexpr float kMinSwingLength = 0.25f;

struct Solve {
    const ClothRig& rig;
    ClothState& s;
    float scale = 1.0f;
    Quat root_rotation{};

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

Quat node_frame(const Solve& solve, std::size_t n) {
    return quat_normalize(quat_multiply(solve.s.turn[n], solve.s.rest_rot[n]));
}

Quat to_local(const Quat& frame, const Quat& swing) {
    return quat_normalize(quat_multiply(quat_conjugate(frame), quat_multiply(swing, frame)));
}
Quat to_world(const Quat& frame, const Quat& local) {
    return quat_normalize(quat_multiply(frame, quat_multiply(local, quat_conjugate(frame))));
}

void turn_parent(Solve& solve, std::size_t n, const float offset[3]) {
    const ClothNode& node = solve.rig.nodes[n];
    if (node.parent < 0 || !node.primary)
        return;
    const auto j = std::size_t(node.parent);
    float now[3];
    sub3(solve.p(n), solve.p(j), now);
    const Quat swing = rotation_between(offset, now);
    solve.s.hold[j] = to_local(node_frame(solve, j), swing);
    solve.s.turn[j] = quat_normalize(quat_multiply(swing, solve.s.turn[j]));
}

void replay(Solve& solve) {
    const auto& nodes = solve.rig.nodes;
    for (std::size_t n = 0; n < nodes.size(); ++n) {
        const ClothNode& node = nodes[n];
        solve.s.turn[n] = node.parent >= 0 ? solve.s.turn[std::size_t(node.parent)] : Quat{};
        float rest[3], offset[3];
        carried_rest(solve, n, rest, offset);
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
        if (!solve.s.kinematic[n]) {
            const Quat swing = to_world(node_frame(solve, n), solve.s.hold[n]);
            solve.s.turn[n] = quat_normalize(quat_multiply(swing, solve.s.turn[n]));
        }
    }
}

bool sample_sdf_local(const ClothSdfCollider& sdf, const float local[3], float& out_dist,
                      float out_grad[3]) noexcept {
    float span[3];
    float u[3];
    for (int i = 0; i < 3; ++i) {
        span[i] = sdf.local_max[i] - sdf.local_min[i];
        if (!(span[i] > 1e-5f))
            return false;
        u[i] = (local[i] - sdf.local_min[i]) / span[i];
    }
    if (u[0] < -0.1f || u[0] > 1.1f || u[1] < -0.1f || u[1] > 1.1f || u[2] < -0.1f || u[2] > 1.1f)
        return false;

    const auto sample_grid = [&](float gx, float gy, float gz) noexcept -> float {
        const float fx = std::clamp(gx, 0.0f, 1.0f) * float(sdf.width - 1);
        const float fy = std::clamp(gy, 0.0f, 1.0f) * float(sdf.height - 1);
        const float fz = std::clamp(gz, 0.0f, 1.0f) * float(sdf.depth - 1);
        const std::uint32_t x0 = std::min(sdf.width - 1, std::uint32_t(std::floor(fx)));
        const std::uint32_t y0 = std::min(sdf.height - 1, std::uint32_t(std::floor(fy)));
        const std::uint32_t z0 = std::min(sdf.depth - 1, std::uint32_t(std::floor(fz)));
        const std::uint32_t x1 = std::min(sdf.width - 1, x0 + 1);
        const std::uint32_t y1 = std::min(sdf.height - 1, y0 + 1);
        const std::uint32_t z1 = std::min(sdf.depth - 1, z0 + 1);
        const float tx = fx - float(x0);
        const float ty = fy - float(y0);
        const float tz = fz - float(z0);
        const auto at = [&](std::uint32_t x, std::uint32_t y, std::uint32_t z) noexcept -> float {
            const std::size_t idx =
                (std::size_t(z) * std::size_t(sdf.height) + std::size_t(y)) *
                    std::size_t(sdf.width) +
                std::size_t(x);
            return sdf.distances[idx];
        };
        const float c000 = at(x0, y0, z0), c100 = at(x1, y0, z0);
        const float c010 = at(x0, y1, z0), c110 = at(x1, y1, z0);
        const float c001 = at(x0, y0, z1), c101 = at(x1, y0, z1);
        const float c011 = at(x0, y1, z1), c111 = at(x1, y1, z1);
        const float c00 = c000 + (c100 - c000) * tx;
        const float c10 = c010 + (c110 - c010) * tx;
        const float c01 = c001 + (c101 - c001) * tx;
        const float c11 = c011 + (c111 - c011) * tx;
        const float c0 = c00 + (c10 - c00) * ty;
        const float c1 = c01 + (c11 - c01) * ty;
        return c0 + (c1 - c0) * tz;
    };

    out_dist = sample_grid(u[0], u[1], u[2]);
    if (!std::isfinite(out_dist))
        return false;
    const float eps_x = 1.0f / float(std::max<std::uint32_t>(2, sdf.width - 1));
    const float eps_y = 1.0f / float(std::max<std::uint32_t>(2, sdf.height - 1));
    const float eps_z = 1.0f / float(std::max<std::uint32_t>(2, sdf.depth - 1));
    out_grad[0] = (sample_grid(u[0] + eps_x, u[1], u[2]) - sample_grid(u[0] - eps_x, u[1], u[2])) /
                  (2.0f * eps_x * span[0]);
    out_grad[1] = (sample_grid(u[0], u[1] + eps_y, u[2]) - sample_grid(u[0], u[1] - eps_y, u[2])) /
                  (2.0f * eps_y * span[1]);
    out_grad[2] = (sample_grid(u[0], u[1], u[2] + eps_z) - sample_grid(u[0], u[1], u[2] - eps_z)) /
                  (2.0f * eps_z * span[2]);
    return finite3(out_grad);
}

bool push_out_sdf(const Solve& solve, std::size_t n, float p[3]) noexcept {
    const ClothRig& rig = solve.rig;
    if (rig.sdf_colliders.empty())
        return false;
    const ClothNode& node = rig.nodes[n];
    bool moved = false;
    for (const ClothSdfCollider& sdf : rig.sdf_colliders) {
        if (sdf.bone < 0 || std::size_t(sdf.bone) >= solve.s.world.size() || sdf.bone == node.bone)
            continue;
        if ((node.mask & sdf.mask) == 0)
            continue;
        if (!sdf.allowed_nodes.empty() &&
            std::find(sdf.allowed_nodes.begin(), sdf.allowed_nodes.end(), std::uint16_t(n)) ==
                sdf.allowed_nodes.end())
            continue;
        const BoneTransform& frame = solve.s.world[std::size_t(sdf.bone)];
        float local[3];
        to_frame(frame, p, local);
        const float margin = node.radius;
        if (local[0] < sdf.local_min[0] - margin || local[0] > sdf.local_max[0] + margin ||
            local[1] < sdf.local_min[1] - margin || local[1] > sdf.local_max[1] + margin ||
            local[2] < sdf.local_min[2] - margin || local[2] > sdf.local_max[2] + margin)
            continue;
        float dist = 0.0f;
        float grad[3]{};
        if (!sample_sdf_local(sdf, local, dist, grad))
            continue;
        const float depth = margin - dist;
        if (!(depth > 1e-4f))
            continue;
        const float gl = length3(grad);
        if (gl > 1e-5f) {
            for (int i = 0; i < 3; ++i)
                local[i] += (grad[i] / gl) * depth;
            apply_frame(frame, local, p);
            moved = true;
        }
    }
    return moved;
}

bool enforce_stray_for_node(const Solve& solve, std::size_t n, float p[3],
                            const std::vector<float>& positions) noexcept {
    const ClothRig& rig = solve.rig;
    if (rig.stray_radii.empty() && rig.stray_boxes.empty())
        return false;
    bool moved = false;
    for (const ClothStrayRadius& sr : rig.stray_radii) {
        if (sr.node != n || !(sr.max_dist >= 0.0f))
            continue;
        const float* ref = nullptr;
        if (sr.ref_node == int(n) || sr.ref_node < 0) {
            if (sr.ref_bone >= 0 && sr.ref_bone != rig.nodes[n].bone &&
                std::size_t(sr.ref_bone) < solve.s.world.size())
                ref = solve.s.world[std::size_t(sr.ref_bone)].position;
            else
                ref = solve.t(n);
        } else if (std::size_t(sr.ref_node) * 3 + 2 < positions.size()) {
            ref = &positions[std::size_t(sr.ref_node) * 3];
        } else {
            ref = solve.t(n);
        }
        float d[3];
        sub3(p, ref, d);
        const float dist = length3(d);
        const float limit = sr.max_dist * solve.scale;
        if (dist > limit && dist > 1e-5f) {
            const float excess = (dist - limit) * sr.relaxation;
            const float pull = excess / dist;
            for (int i = 0; i < 3; ++i)
                p[i] -= d[i] * pull;
            moved = true;
        }
    }
    for (const ClothStrayBox& sb : rig.stray_boxes) {
        if (sb.node != n)
            continue;
        BoneTransform frame{};
        if (sb.ref_bone >= 0 && std::size_t(sb.ref_bone) < solve.s.world.size()) {
            frame = solve.s.world[std::size_t(sb.ref_bone)];
        } else {
            for (int i = 0; i < 3; ++i)
                frame.position[i] = solve.t(n)[i];
            frame.scale = solve.scale;
            frame.rotation = solve.s.rest_rot[n];
        }
        float local[3];
        to_frame(frame, p, local);
        bool clamped = false;
        for (int i = 0; i < 3; ++i) {
            const float c = std::clamp(local[i], sb.min_v[i], sb.max_v[i]);
            if (c != local[i]) {
                local[i] = c;
                clamped = true;
            }
        }
        if (clamped) {
            apply_frame(frame, local, p);
            moved = true;
        }
    }
    return moved;
}

void resolve_self_collision(const Solve& solve, std::vector<float>& positions) noexcept {
    const ClothRig& rig = solve.rig;
    if (rig.self_collision_layers.empty())
        return;
    constexpr std::size_t kMaxPairsPerLayer = 2048;
    for (const ClothSelfCollisionLayer& layer : rig.self_collision_layers) {
        const std::size_t m = layer.nodes.size();
        std::size_t checked = 0;
        for (std::size_t ia = 0; ia < m && checked < kMaxPairsPerLayer; ++ia) {
            const std::uint16_t a = layer.nodes[ia];
            if (a >= rig.nodes.size() || !rig.nodes[a].sheet || solve.s.kinematic[a] ||
                rig.nodes[a].mode == ClothMode::Pinned)
                continue;
            const ClothNode& na = rig.nodes[a];
            for (std::size_t ib = ia + 1; ib < m && checked < kMaxPairsPerLayer; ++ib) {
                const std::uint16_t b = layer.nodes[ib];
                if (b >= rig.nodes.size() || !rig.nodes[b].sheet || solve.s.kinematic[b] ||
                    rig.nodes[b].mode == ClothMode::Pinned)
                    continue;
                const ClothNode& nb = rig.nodes[b];
                if (na.parent == int(b) || nb.parent == int(a))
                    continue;
                if (layer.flags != 0 && (na.mask & nb.mask) == 0)
                    continue;
                ++checked;
                const float min_sep = std::max(0.25f, na.radius + nb.radius) * solve.scale;
                float* pa = &positions[std::size_t(a) * 3];
                float* pb = &positions[std::size_t(b) * 3];
                float d[3];
                sub3(pb, pa, d);
                const float dist = length3(d);
                if (!(dist > 1e-5f) || dist >= min_sep)
                    continue;
                const float push = (min_sep - dist) * 0.5f / dist;
                for (int k = 0; k < 3; ++k) {
                    pa[k] -= d[k] * push;
                    pb[k] += d[k] * push;
                }
            }
        }
    }
}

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
            if (goal_clear && side_length > 1e-4f && dot3(out, side) < 0.0f) {
                for (int i = 0; i < 3; ++i)
                    side[i] /= side_length;
                const float qs = dot3(out, side);
                const float qq = dot3(out, out);
                const float t = -qs + std::sqrt(std::max(0.0f, qs * qs - qq + allowed * allowed));
                for (int i = 0; i < 3; ++i)
                    p[i] += side[i] * t;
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
    if (push_out_sdf(solve, n, p))
        moved = true;
    return moved;
}

void place_shapes(Solve& solve) {
    const auto& colliders = solve.rig.colliders;
    solve.s.shapes.resize(colliders.size() * 12);
    for (std::size_t c = 0; c < colliders.size(); ++c)
        world_shape(colliders[c], solve.s.world, &solve.s.shapes[c * 12]);
}

void drape(Solve& solve) {
    const ClothRig& rig = solve.rig;
    ClothState& s = solve.s;
    const std::size_t count = rig.nodes.size();
    s.drape.resize(count * 3);
    for (std::size_t k = 0; k < count * 3; ++k)
        s.drape[k] = s.position[k];
    auto q = [&](std::size_t n) { return &s.drape[n * 3]; };
    if (rig.sheet_nodes) {
        auto movable = [&](std::size_t n) { return rig.nodes[n].sheet && !s.kinematic[n]; };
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
            if (rig.colliders.empty() && rig.sdf_colliders.empty())
                return;
            for (std::size_t n = 0; n < count; ++n)
                if (movable(n))
                    push_out(solve, n, q(n));
        };
        const bool shaped = !rig.colliders.empty() || !rig.sdf_colliders.empty() || !rig.links.empty();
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
        for (std::size_t n = 0; n < count; ++n) {
            if (!movable(n))
                continue;
            const float floor =
                s.floor + std::clamp(rig.nodes[n].radius, kClothFloorClearance, 2.0f) * solve.scale;
            q(n)[2] = std::max(q(n)[2], floor);
        }
    }
    resolve_self_collision(solve, s.drape);
    if (!rig.stray_radii.empty() || !rig.stray_boxes.empty()) {
        for (std::size_t n = 0; n < count; ++n)
            if (rig.nodes[n].sheet && !s.kinematic[n] && rig.nodes[n].mode != ClothMode::Pinned)
                enforce_stray_for_node(solve, n, q(n), s.drape);
    }
}

Quat fit_rotation(const float a[9], Quat q, int iterations) noexcept {
    for (int it = 0; it < iterations; ++it) {
        float omega[3] = {0.0f, 0.0f, 0.0f};
        float denominator = 0.0f;
        for (int c = 0; c < 3; ++c) {
            float e[3] = {0.0f, 0.0f, 0.0f}, r[3];
            e[c] = 1.0f;
            quat_rotate(q, e, r);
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
    std::vector<float>& sum = s.rot_fit;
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

void integrate(Solve& solve, const ClothSettings& settings, const ClothEnvironment& env,
               float h) {
    const auto& rig = solve.rig;
    ClothState& s = solve.s;
    const float scale = solve.scale;
    const float spring_base =
        kSpringMin + (kSpringMax - kSpringMin) * std::pow(std::clamp(settings.stiffness, 0.0f, 1.0f), 1.4f);
    const float extra_vel_drag =
        rig.physics.has_vel_air_drag ? std::clamp(rig.physics.vel_air_drag, 0.0f, 20.0f) : 0.0f;
    const float extra_exp_drag =
        rig.physics.has_exp_air_drag ? std::clamp(rig.physics.exp_air_drag, 0.0f, 1.0f) : 0.0f;
    const float decay = std::exp(-(kDampingMin +
                                   (kDampingMax - kDampingMin) *
                                       std::clamp(settings.damping, 0.0f, 1.0f) +
                                   extra_vel_drag) *
                                 h);
    const float gravity_scale =
        rig.physics.has_gravity_scale ? std::clamp(rig.physics.gravity_scale, 0.0f, 4.0f) : 1.0f;
    const float gravity =
        kGravity * gravity_scale * std::clamp(settings.gravity, 0.0f, kClothStrengthMax) * scale;
    const float wind_amount = kWindGain * std::clamp(settings.wind, 0.0f, kClothStrengthMax);
    const bool use_authored_wind =
        (rig.physics.has_windage && rig.physics.windage > 1e-4f) ||
        (rig.physics.has_wind_drag && rig.physics.wind_drag > 1e-4f);
    const float authored_windage =
        rig.physics.has_windage ? std::clamp(rig.physics.windage, 0.0f, 20.0f) : 0.0f;
    const float authored_wind_drag =
        rig.physics.has_wind_drag ? std::clamp(rig.physics.wind_drag, 0.0f, 20.0f) : 0.0f;
    const float max_swing = kClothMaxSwingDeg * kPi / 180.0f;
    const float tail_spring =
        kSpringMin + (kSpringMax - kSpringMin) *
                         std::pow(0.75f + 0.25f * std::clamp(settings.stiffness, 0.0f, 1.0f), 1.4f);
    const float tail_decay =
        std::exp(-(kDampingMin + (kDampingMax - kDampingMin) *
                                     (0.8f + 0.2f * std::clamp(settings.damping, 0.0f, 1.0f))) *
                 h);
    const float tail_swing = kClothTailMaxSwingDeg * kPi / 180.0f;
    const double clock = s.clock;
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
        float spring = (tail ? tail_spring : spring_base) * (1.0f - 0.45f * node.weight) *
                       std::max(1.0f, kAngularLength * scale / length);
        if (node.sheet && node.drive_count) {
            const float lb = length3(node.rest_dir), la = length3(animated);
            if (lb > 1e-4f && la > 1e-4f) {
                const float lift = animated[2] / la - node.rest_dir[2] / lb;
                const float u = std::clamp((0.8f - lift) / 0.45f, 0.0f, 1.0f);
                spring *= kClothDrapeSpring + (1.0f - kClothDrapeSpring) * u * u * (3.0f - 2.0f * u);
            }
        }
        const float node_decay = tail ? tail_decay : decay;
        float wind_accel[3] = {env.wind[0] * catch_wind, env.wind[1] * catch_wind,
                               env.wind[2] * catch_wind};
        if (use_authored_wind && n < rig.wind_bases.size() && rig.wind_bases[n].valid) {
            const ClothWindBasis& wb = rig.wind_bases[n];
            const auto& world = solve.s.world;
            if (std::size_t(wb.x0) < world.size() && std::size_t(wb.x1) < world.size() &&
                std::size_t(wb.y0) < world.size() && std::size_t(wb.y1) < world.size()) {
                float ex[3], ey[3];
                sub3(world[std::size_t(wb.x1)].position, world[std::size_t(wb.x0)].position, ex);
                sub3(world[std::size_t(wb.y1)].position, world[std::size_t(wb.y0)].position, ey);
                float normal[3] = {ex[1] * ey[2] - ex[2] * ey[1],
                                   ex[2] * ey[0] - ex[0] * ey[2],
                                   ex[0] * ey[1] - ex[1] * ey[0]};
                const float nlen = length3(normal);
                if (nlen > 1e-5f) {
                    for (int i = 0; i < 3; ++i)
                        normal[i] /= nlen;
                    const float w_scale =
                        std::clamp(settings.wind, 0.0f, kClothStrengthMax) * gust * scale;
                    float rel[3] = {env.wind[0] * w_scale - v[0], env.wind[1] * w_scale - v[1],
                                    env.wind[2] * w_scale - v[2]};
                    const float vn = dot3(rel, normal);
                    for (int i = 0; i < 3; ++i) {
                        const float norm_c = vn * normal[i];
                        const float tang_c = rel[i] - norm_c;
                        wind_accel[i] = authored_windage * norm_c + authored_wind_drag * tang_c;
                    }
                }
            }
        }
        const float cur_speed = extra_exp_drag > 0.0f ? length3(v) : 0.0f;
        const float exp_factor =
            extra_exp_drag > 0.0f ? std::exp(-extra_exp_drag * cur_speed * h * 0.01f) : 1.0f;
        const float eff_decay = node_decay * exp_factor;
        for (int i = 0; i < 3; ++i) {
            float a = wind_accel[i] + spring * (at[i] - p[i]);
            if (i == 2)
                a -= gravity;
            v[i] = v[i] * eff_decay + a * h;
            p[i] += v[i] * h;
        }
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
        const float floor = s.floor + std::clamp(node.radius, kClothFloorClearance, 2.0f) * scale;
        for (int pass = 0; pass < 3 && p[2] < floor; ++pass) {
            p[2] = floor;
            project();
        }
        if (node.sheet && p[2] < floor)
            p[2] = floor;
        if ((!rig.stray_radii.empty() || !rig.stray_boxes.empty()) &&
            enforce_stray_for_node(solve, n, p, s.position) && !node.sheet) {
            project();
        }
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

}

// -----------------------------------------------------------------------------
// MIT ValveResourceFormat JiggleBoneSolver C++17 port
// Ported from ValveResourceFormat (MIT License, Copyright (c) 2015
// ValveResourceFormat Contributors): Renderer/Animation/JiggleBoneSolver.cs.
namespace {

constexpr float kJiggleMaxTimeStep = 1.0f / 20.0f;
constexpr float kJiggleMinLenSq = 1e-12f;
constexpr float kJiggleResetDot = -0.9f;

void jiggle_cross(const float a[3], const float b[3], float out[3]) noexcept {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

void jiggle_safe_normalize(const float v[3], const float fallback[3], float out[3]) noexcept {
    const float len2 = dot3(v, v);
    if (len2 > kJiggleMinLenSq && std::isfinite(len2)) {
        const float inv = 1.0f / std::sqrt(len2);
        for (int i = 0; i < 3; ++i)
            out[i] = v[i] * inv;
        return;
    }
    for (int i = 0; i < 3; ++i)
        out[i] = fallback[i];
}

Quat quat_from_basis(const float forward[3], const float left[3], const float up[3]) noexcept {
    const float m00 = forward[0], m01 = left[0], m02 = up[0];
    const float m10 = forward[1], m11 = left[1], m12 = up[1];
    const float m20 = forward[2], m21 = left[2], m22 = up[2];
    const float trace = m00 + m11 + m22;
    Quat q{};
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(std::max(1e-12f, 1.0f + m00 - m11 - m22)) * 2.0f;
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(std::max(1e-12f, 1.0f + m11 - m00 - m22)) * 2.0f;
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(std::max(1e-12f, 1.0f + m22 - m00 - m11)) * 2.0f;
        q.w = (m10 - m01) / s;
        q.x = (m02 + m20) / s;
        q.y = (m12 + m21) / s;
        q.z = 0.25f * s;
    }
    return quat_normalize(q);
}

struct JiggleGoal {
    float sign = 1.0f;
    float pos[3]{};
    float forward[3]{};
    float left[3]{};
    float up[3]{};
    float tip[3]{};
};

JiggleGoal make_jiggle_goal(const BoneTransform& xform, float sign, float length) noexcept {
    JiggleGoal g{};
    g.sign = sign;
    const float ux[3] = {1.0f, 0.0f, 0.0f};
    const float uy[3] = {0.0f, 1.0f, 0.0f};
    const float uz[3] = {0.0f, 0.0f, 1.0f};
    float ax[3], ay[3], az[3];
    quat_rotate(xform.rotation, ux, ax);
    quat_rotate(xform.rotation, uy, ay);
    quat_rotate(xform.rotation, uz, az);
    for (int i = 0; i < 3; ++i) {
        g.pos[i] = xform.position[i];
        g.forward[i] = sign * ax[i];
        g.left[i] = sign * ay[i];
        g.up[i] = sign * az[i];
        g.tip[i] = g.pos[i] + length * g.forward[i];
    }
    return g;
}

BoneTransform create_jiggle_frame(const float forward[3], const JiggleGoal& goal) noexcept {
    float goal_up[3], goal_left[3], raw_left[3], left[3], up[3];
    for (int i = 0; i < 3; ++i) {
        goal_up[i] = goal.sign * goal.up[i];
        goal_left[i] = goal.sign * goal.left[i];
    }
    jiggle_cross(goal_up, forward, raw_left);
    jiggle_safe_normalize(raw_left, goal_left, left);
    jiggle_cross(forward, left, up);
    BoneTransform out{};
    out.rotation = quat_from_basis(forward, left, up);
    for (int i = 0; i < 3; ++i)
        out.position[i] = goal.pos[i];
    out.scale = 1.0f;
    return out;
}

bool try_clamp_val(float& value, float lo, float hi) noexcept {
    if (value < lo) {
        value = lo;
        return true;
    }
    if (value > hi) {
        value = hi;
        return true;
    }
    return false;
}

void jiggle_closest_params(const float p0[3], const float p1[3], const float q0[3],
                           const float q1[3], float& out_s, float& out_t) noexcept {
    float d1[3], d2[3], plane[3], toward[3], qp[3];
    sub3(q1, q0, d1);
    sub3(p1, p0, d2);
    jiggle_cross(d1, d2, plane);
    jiggle_cross(d1, plane, toward);
    const float denom = dot3(d2, toward);
    float s = 0.0f;
    if (std::fabs(denom) > kJiggleMinLenSq) {
        sub3(q0, p0, qp);
        s = std::clamp(dot3(qp, toward) / denom, 0.0f, 1.0f);
    }
    const float len2 = dot3(d1, d1);
    float t = 0.0f;
    if (len2 > kJiggleMinLenSq) {
        float pt[3], diff[3];
        for (int i = 0; i < 3; ++i)
            pt[i] = p0[i] + s * d2[i];
        sub3(pt, q0, diff);
        t = std::clamp(dot3(diff, d1) / len2, 0.0f, 1.0f);
    }
    out_s = s;
    out_t = t;
}

void jiggle_collide(const FeJiggleBone& jiggle, ClothJiggleState& st, const JiggleGoal& goal,
                    const std::vector<ClothJiggleCollider>& world_colliders) noexcept {
    const bool filter_mask = (jiggle.flags & kJiggleCollisionMask) != 0;
    float diff[3], dir[3], signed_dir[3];
    sub3(st.tip_pos, goal.pos, diff);
    jiggle_safe_normalize(diff, goal.forward, dir);
    for (int i = 0; i < 3; ++i)
        signed_dir[i] = goal.sign * dir[i];
    const BoneTransform bone = create_jiggle_frame(signed_dir, goal);
    float cap_s[3], cap_e[3];
    apply_frame(bone, jiggle.point0, cap_s);
    apply_frame(bone, jiggle.point1, cap_e);
    const float tip_before[3] = {st.tip_pos[0], st.tip_pos[1], st.tip_pos[2]};

    for (const ClothJiggleCollider& col : world_colliders) {
        if (filter_mask && (col.collision_mask & jiggle.collision_mask) == 0)
            continue;
        float cap_t = 0.0f, col_t = 0.0f;
        jiggle_closest_params(cap_s, cap_e, col.start, col.end, cap_t, col_t);
        float cap_pt[3], col_pt[3], sep[3], start_sep[3];
        for (int i = 0; i < 3; ++i) {
            cap_pt[i] = cap_s[i] + (cap_e[i] - cap_s[i]) * cap_t;
            col_pt[i] = col.start[i] + (col.end[i] - col.start[i]) * col_t;
        }
        const float cap_r = jiggle.radius0 + (jiggle.radius1 - jiggle.radius0) * cap_t;
        const float col_r = col.start[3] + (col.end[3] - col.start[3]) * col_t;
        const float start_reach = col_r + jiggle.radius0;
        sub3(col_pt, cap_s, start_sep);
        if (start_reach * start_reach >= dot3(start_sep, start_sep))
            continue;
        sub3(cap_pt, col_pt, sep);
        const float dist2 = dot3(sep, sep);
        const float r_sum = cap_r + col_r;
        if (r_sum * r_sum <= dist2 || dist2 < kJiggleMinLenSq)
            continue;
        const float lever = jiggle.point0[0] + (jiggle.point1[0] - jiggle.point0[0]) * cap_t;
        if (std::fabs(lever) < 1e-6f)
            continue;
        const float dist = std::sqrt(dist2);
        const float push_scale = ((r_sum - dist) / dist) * (jiggle.length / lever);
        for (int i = 0; i < 3; ++i)
            st.tip_pos[i] += sep[i] * push_scale;
    }

    float pushed[3];
    sub3(st.tip_pos, tip_before, pushed);
    const float pushed_len2 = dot3(pushed, pushed);
    if (pushed_len2 > 1e-8f) {
        const float d = dot3(st.tip_vel, pushed) / pushed_len2;
        for (int i = 0; i < 3; ++i)
            st.tip_vel[i] -= d * pushed[i];
    }
}

void jiggle_apply_angle_range(ClothJiggleState& st, const float goal_pos[3], const float forward[3],
                              const float side[3], const float axis[3], float min_a, float max_a,
                              float friction, float bounce) noexcept {
    float along[3];
    sub3(st.tip_pos, goal_pos, along);
    float angle = std::atan2(dot3(side, along), dot3(forward, along));
    if (!try_clamp_val(angle, min_a, max_a))
        return;
    const float s = std::sin(angle), c = std::cos(angle);
    float lim_fwd[3], lim_nrm[3];
    for (int i = 0; i < 3; ++i) {
        lim_fwd[i] = c * forward[i] + s * side[i];
        lim_nrm[i] = c * side[i] - s * forward[i];
    }
    const float d_axis = dot3(axis, along);
    const float d_fwd = dot3(lim_fwd, along);
    for (int i = 0; i < 3; ++i)
        st.tip_pos[i] = goal_pos[i] + d_axis * axis[i] + d_fwd * lim_fwd[i];

    const float v_nrm = dot3(lim_nrm, st.tip_vel);
    const float v_axis = dot3(axis, st.tip_vel);
    const float v_fwd = dot3(lim_fwd, st.tip_vel);
    for (int i = 0; i < 3; ++i) {
        const float plane_v = v_axis * axis[i] + v_fwd * lim_fwd[i];
        st.tip_acc[i] -= friction * plane_v;
        st.tip_vel[i] = plane_v - bounce * v_nrm * lim_nrm[i];
    }
}

void jiggle_simulate_tip(const FeJiggleBone& jiggle, ClothJiggleState& st, const JiggleGoal& goal,
                         float dt, float stiff_scale, float damp_scale,
                         const std::vector<ClothJiggleCollider>& world_colliders,
                         float out_dir[3]) noexcept {
    float acc[3] = {st.tip_acc[0], st.tip_acc[1], st.tip_acc[2] - jiggle.tip_mass};
    st.tip_acc[0] = st.tip_acc[1] = st.tip_acc[2] = 0.0f;

    if ((jiggle.flags & kJiggleFlexible) != 0) {
        float err[3];
        sub3(goal.tip, st.tip_pos, err);
        const float yaw_acc = (jiggle.yaw_stiffness * stiff_scale) * dot3(goal.left, err) -
                              (jiggle.yaw_damping * damp_scale) * dot3(goal.left, st.tip_vel);
        const float pitch_acc = (jiggle.pitch_stiffness * stiff_scale) * dot3(goal.up, err) -
                                (jiggle.pitch_damping * damp_scale) * dot3(goal.up, st.tip_vel);
        for (int i = 0; i < 3; ++i)
            acc[i] += yaw_acc * goal.left[i] + pitch_acc * goal.up[i];

        if ((jiggle.flags & kJiggleLengthConstraint) == 0) {
            const float along_acc =
                (jiggle.along_stiffness * stiff_scale) * dot3(goal.forward, err) -
                (jiggle.along_damping * damp_scale) * dot3(goal.forward, st.tip_vel);
            for (int i = 0; i < 3; ++i)
                acc[i] += along_acc * goal.forward[i];
        }
    }

    for (int i = 0; i < 3; ++i) {
        st.tip_vel[i] += acc[i] * dt;
        st.tip_pos[i] += st.tip_vel[i] * dt;
    }

    if ((jiggle.flags & kJiggleCollision) != 0)
        jiggle_collide(jiggle, st, goal, world_colliders);
    if ((jiggle.flags & kJiggleYawConstraint) != 0)
        jiggle_apply_angle_range(st, goal.pos, goal.forward, goal.left, goal.up, jiggle.min_yaw,
                                 jiggle.max_yaw, jiggle.yaw_friction, jiggle.yaw_bounce);
    if ((jiggle.flags & kJigglePitchConstraint) != 0)
        jiggle_apply_angle_range(st, goal.pos, goal.forward, goal.up, goal.left, jiggle.min_pitch,
                                 jiggle.max_pitch, jiggle.pitch_friction, jiggle.pitch_bounce);

    float diff[3];
    sub3(st.tip_pos, goal.pos, diff);
    jiggle_safe_normalize(diff, goal.forward, out_dir);

    if ((jiggle.flags & kJiggleAngleConstraint) != 0) {
        const float d = std::clamp(dot3(out_dir, goal.forward), -1.0f, 1.0f);
        const float ang = std::acos(d);
        if (ang > jiggle.angle_limit) {
            const float max_d = 2.0f * jiggle.length * std::sin(jiggle.angle_limit * 0.5f);
            float away[3], away_n[3];
            const float zero[3] = {0.0f, 0.0f, 0.0f};
            sub3(st.tip_pos, goal.tip, away);
            jiggle_safe_normalize(away, zero, away_n);
            for (int i = 0; i < 3; ++i)
                st.tip_pos[i] = goal.tip[i] + max_d * away_n[i];
            sub3(st.tip_pos, goal.pos, diff);
            jiggle_safe_normalize(diff, goal.forward, out_dir);
        }
    }

    if ((jiggle.flags & kJiggleLengthConstraint) != 0) {
        for (int i = 0; i < 3; ++i)
            st.tip_pos[i] = goal.pos[i] + jiggle.length * out_dir[i];
        const float radial = dot3(st.tip_vel, out_dir);
        for (int i = 0; i < 3; ++i)
            st.tip_vel[i] -= radial * out_dir[i];
    }
}

void jiggle_simulate_base(const FeJiggleBone& jiggle, ClothJiggleState& st, const JiggleGoal& goal,
                          float dt, float stiff_scale, float damp_scale,
                          float out_pos[3]) noexcept {
    float err[3], acc[3];
    sub3(goal.pos, st.base_pos, err);
    for (int i = 0; i < 3; ++i) {
        acc[i] = st.base_acc[i] + (jiggle.base_stiffness * stiff_scale) * err[i] -
                 (jiggle.base_damping * damp_scale) * st.base_vel[i];
        if (i == 2)
            acc[i] -= jiggle.base_mass;
        st.base_vel[i] += acc[i] * dt;
        st.base_pos[i] += st.base_vel[i] * dt;
        st.base_acc[i] = 0.0f;
    }
    float offset[3];
    sub3(st.base_pos, goal.pos, offset);
    float loc[3] = {dot3(goal.left, offset), dot3(goal.up, offset), dot3(goal.forward, offset)};
    const float loc_v[3] = {dot3(goal.left, st.base_vel), dot3(goal.up, st.base_vel),
                            dot3(goal.forward, st.base_vel)};
    if (try_clamp_val(loc[0], jiggle.base_min_left, jiggle.base_max_left))
        for (int i = 0; i < 3; ++i)
            st.base_acc[i] -= jiggle.base_left_friction * (loc_v[1] * goal.up[i] + loc_v[2] * goal.forward[i]);
    if (try_clamp_val(loc[1], jiggle.base_min_up, jiggle.base_max_up))
        for (int i = 0; i < 3; ++i)
            st.base_acc[i] -= jiggle.base_up_friction * (loc_v[0] * goal.left[i] + loc_v[2] * goal.forward[i]);
    if (try_clamp_val(loc[2], jiggle.base_min_forward, jiggle.base_max_forward))
        for (int i = 0; i < 3; ++i)
            st.base_acc[i] -= jiggle.base_forward_friction * (loc_v[0] * goal.left[i] + loc_v[1] * goal.up[i]);

    for (int i = 0; i < 3; ++i) {
        st.base_pos[i] =
            goal.pos[i] + loc[0] * goal.left[i] + loc[1] * goal.up[i] + loc[2] * goal.forward[i];
        st.base_vel[i] = (st.base_pos[i] - st.base_last_pos[i]) / dt;
        st.base_last_pos[i] = st.base_pos[i];
        out_pos[i] = st.base_pos[i];
    }
}

BoneTransform jiggle_simulate_one(const FeJiggleBone& jiggle, ClothJiggleState& st,
                                  const BoneTransform& goal_xform, float dt, float stiff_scale,
                                  float damp_scale,
                                  const std::vector<ClothJiggleCollider>& world_colliders) noexcept {
    const float sign = (jiggle.flags & kJiggleInvertAxes) != 0 ? -1.0f : 1.0f;
    const JiggleGoal goal = make_jiggle_goal(goal_xform, sign, jiggle.length);

    const bool state_finite =
        finite3(st.tip_pos) && finite3(st.tip_vel) && finite3(st.tip_acc) &&
        finite3(st.base_pos) && finite3(st.base_vel) && finite3(st.base_acc) &&
        finite3(st.base_last_pos);
    bool flipped = false;
    if (st.initialized && state_finite) {
        float d[3], cur_dir[3];
        sub3(st.tip_pos, goal.pos, d);
        jiggle_safe_normalize(d, goal.forward, cur_dir);
        flipped = dot3(cur_dir, goal.forward) < kJiggleResetDot;
    }
    if (!st.initialized || !state_finite || flipped) {
        st = ClothJiggleState{};
        st.initialized = true;
        for (int i = 0; i < 3; ++i) {
            st.base_pos[i] = goal.pos[i];
            st.base_last_pos[i] = goal.pos[i];
            st.tip_pos[i] = goal.tip[i];
        }
    }

    float dir[3] = {goal.forward[0], goal.forward[1], goal.forward[2]};
    if (dt > 0.0f) {
        // Substep explicit Euler (<= 8 ms) to keep high-stiffness/damping assets stable.
        constexpr float kMaxSubDt = 0.008f;
        const int substeps = std::clamp(int(std::ceil(dt / kMaxSubDt)), 1, 8);
        const float sub_dt = dt / float(substeps);
        constexpr float kMaxTipSpeed = 20000.0f;
        for (int step_i = 0; step_i < substeps; ++step_i) {
            if ((jiggle.flags & (kJiggleFlexible | kJiggleRigid)) != 0)
                jiggle_simulate_tip(jiggle, st, goal, sub_dt, stiff_scale, damp_scale,
                                    world_colliders, dir);
            for (int i = 0; i < 3; ++i) {
                if (!std::isfinite(st.tip_vel[i]))
                    st.tip_vel[i] = 0.0f;
                else
                    st.tip_vel[i] = std::clamp(st.tip_vel[i], -kMaxTipSpeed, kMaxTipSpeed);
            }
        }
    } else if ((jiggle.flags & (kJiggleFlexible | kJiggleRigid)) != 0) {
        // Frozen/paused frame: hold the current tip direction without stepping or snapping.
        float diff[3];
        sub3(st.tip_pos, goal.pos, diff);
        jiggle_safe_normalize(diff, goal.forward, dir);
    }

    if (!finite3(st.tip_pos) || !finite3(dir)) {
        st = ClothJiggleState{};
        st.initialized = true;
        for (int i = 0; i < 3; ++i) {
            st.base_pos[i] = goal.pos[i];
            st.base_last_pos[i] = goal.pos[i];
            st.tip_pos[i] = goal.tip[i];
            dir[i] = goal.forward[i];
        }
    }

    float signed_dir[3] = {sign * dir[0], sign * dir[1], sign * dir[2]};
    BoneTransform result = create_jiggle_frame(signed_dir, goal);
    result.scale = goal_xform.scale;
    if ((jiggle.flags & kJiggleBaseSpring) != 0) {
        if (dt > 0.0f) {
            constexpr float kMaxSubDt = 0.008f;
            const int substeps = std::clamp(int(std::ceil(dt / kMaxSubDt)), 1, 8);
            const float sub_dt = dt / float(substeps);
            for (int step_i = 0; step_i < substeps; ++step_i)
                jiggle_simulate_base(jiggle, st, goal, sub_dt, stiff_scale, damp_scale,
                                     result.position);
        } else {
            for (int i = 0; i < 3; ++i)
                result.position[i] = st.base_pos[i];
        }
    }
    return result;
}

}  // namespace

bool evaluate_jiggle_bones(const ClothRig& rig, const BoneTransform& root, float time_step,
                           std::vector<BoneTransform>& model, ClothState& state,
                           float stiffness_scale, float damping_scale) noexcept {
    const std::size_t n = rig.jiggle_entries.size();
    if (n == 0 || model.size() != rig.bone_count || !finite_transform(root) ||
        !std::isfinite(time_step))
        return false;
    try {
    if (state.jiggle_states.size() != n)
        state.jiggle_states.assign(n, ClothJiggleState{});
    if (time_step < 0.0f || time_step > kJiggleMaxTimeStep) {
        for (ClothJiggleState& js : state.jiggle_states)
            js.initialized = false;
        return true;
    }
    const float clamped_dt = time_step;

    const float s_scale = std::isfinite(stiffness_scale) ? std::clamp(stiffness_scale, 0.0f, 4.0f) : 1.0f;
    const float d_scale = std::isfinite(damping_scale) ? std::clamp(damping_scale, 0.0f, 4.0f) : 1.0f;

    BoneTransform frame{};
    frame.rotation = quat_normalize(root.rotation);
    for (int i = 0; i < 3; ++i)
        frame.position[i] = root.position[i];
    frame.scale = 1.0f;
    const BoneTransform inv_frame = inverse_transform(frame);

    state.jiggle_animated.resize(n);
    state.jiggle_inv_animated.resize(n);
    state.jiggle_has_inv.assign(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const int b = rig.jiggle_entries[i].bone;
        if (b < 0 || std::size_t(b) >= model.size() || !finite_transform(model[std::size_t(b)]))
            continue;
        state.jiggle_animated[i] = model[std::size_t(b)];
        state.jiggle_inv_animated[i] = inverse_transform(state.jiggle_animated[i]);
        state.jiggle_has_inv[i] = 1;
    }

    state.jiggle_world_colliders.resize(rig.jiggle_colliders.size());
    auto update_world_colliders = [&] {
        for (std::size_t c = 0; c < rig.jiggle_colliders.size(); ++c) {
            const ClothJiggleCollider& col = rig.jiggle_colliders[c];
            if (col.bone < 0 || std::size_t(col.bone) >= model.size())
                continue;
            const BoneTransform col_world = concat(frame, model[std::size_t(col.bone)]);
            ClothJiggleCollider wc = col;
            apply_frame(col_world, col.start, wc.start);
            apply_frame(col_world, col.end, wc.end);
            wc.start[3] = col.start[3] * col_world.scale;
            wc.end[3] = col.end[3] * col_world.scale;
            state.jiggle_world_colliders[c] = wc;
        }
    };

    for (std::size_t i = 0; i < n; ++i) {
        const ClothJiggleEntry& entry = rig.jiggle_entries[i];
        if (entry.bone < 0 || std::size_t(entry.bone) >= model.size() || !state.jiggle_has_inv[i])
            continue;
        const BoneTransform current = model[std::size_t(entry.bone)];
        if (!finite_transform(current))
            continue;

        if ((entry.jiggle.flags & kJiggleCollision) != 0)
            update_world_colliders();

        BoneTransform goal_model = state.jiggle_animated[i];
        if ((entry.jiggle.flags & kJiggleGoalFromSimulatedPose) != 0) {
            goal_model = current;
        } else if (entry.parent >= 0 && std::size_t(entry.parent) < n &&
                   state.jiggle_has_inv[std::size_t(entry.parent)]) {
            const BoneTransform& sim_parent =
                model[std::size_t(rig.jiggle_entries[std::size_t(entry.parent)].bone)];
            goal_model =
                concat(sim_parent, concat(state.jiggle_inv_animated[std::size_t(entry.parent)],
                                          state.jiggle_animated[i]));
        }

        const BoneTransform goal_world = concat(frame, goal_model);
        const BoneTransform simulated_world =
            jiggle_simulate_one(entry.jiggle, state.jiggle_states[i], goal_world, clamped_dt,
                                s_scale, d_scale, state.jiggle_world_colliders);
        const BoneTransform simulated_model = concat(inv_frame, simulated_world);
        if (!finite_transform(simulated_model))
            continue;

        const BoneTransform delta = concat(simulated_model, inverse_transform(current));
        model[std::size_t(entry.bone)] = simulated_model;
        for (int desc : entry.descendants) {
            if (desc < 0 || std::size_t(desc) >= model.size())
                continue;
            const BoneTransform updated = concat(delta, model[std::size_t(desc)]);
            if (finite_transform(updated))
                model[std::size_t(desc)] = updated;
        }
    }
    return true;
    } catch (...) {
        return false;
    }
}

bool apply_cloth(const ClothRig& rig, const ClothSettings& settings,
                 const ClothEnvironment& environment, const ClothStep& step,
                 const BoneTransform& root, std::vector<BoneTransform>& model,
                 ClothState& state) noexcept {
    ClothSettings effective = settings;
    float event_stiffness_scale = 1.0f;
    float event_damping_scale = 1.0f;
    if (step.event_override) {
        if (step.event_override->has_enabled)
            effective.enabled = step.event_override->enabled;
        if (std::isfinite(step.event_override->stiffness_scale)) {
            event_stiffness_scale = std::clamp(step.event_override->stiffness_scale, 0.0f, 4.0f);
            effective.stiffness = std::clamp(effective.stiffness * event_stiffness_scale, 0.0f, 1.0f);
        }
        if (std::isfinite(step.event_override->damping_scale)) {
            event_damping_scale = std::clamp(step.event_override->damping_scale, 0.0f, 4.0f);
            effective.damping = std::clamp(effective.damping * event_damping_scale, 0.0f, 1.0f);
        }
    }
    if (rig.empty() || !effective.enabled) {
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
    if (rig.nodes.empty()) {
        const float jdt = step.cut          ? -1.0f
                          : effective.freeze ? 0.0f
                                             : std::clamp(step.dt, 0.0f, kClothMaxStep);
        return evaluate_jiggle_bones(rig, root, jdt, model, state, event_stiffness_scale,
                                     event_damping_scale);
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
            const BoneTransform& animated = s.world[std::size_t(node.bone)];
            for (int i = 0; i < 3; ++i)
                s.target[n * 3 + i] = animated.position[i];
            s.rest_rot[n] = animated.rotation;
            s.rest_scale[n] = animated.scale;
            bool kinematic = node.parent >= 0 && s.kinematic[std::size_t(node.parent)];
            if (!kinematic && node.kind == ClothKind::Tail && !effective.tails)
                kinematic = true;
            if (!kinematic && step.pose)
                kinematic = step.pose->find(node.key) != nullptr;
            s.kinematic[n] = kinematic ? 1 : 0;
        }
        if (rig.contacts.size() != count * rig.colliders.size()) {
            state.reset();
            return false;
        }
        s.goal.assign(s.target.begin(), s.target.end());
        for (std::size_t n = 0; rig.driven_nodes && n < count; ++n)
            if (rig.nodes[n].drive_count && !s.kinematic[n]) {
                drive_goal(rig, n, s.world, &s.goal[n * 3]);
                for (int i = 0; i < 3; ++i)
                    s.target[n * 3 + i] = s.goal[n * 3 + i];
            }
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

        float jump[3];
        sub3(base.position, s.root, jump);
        const bool snap = !s.valid || step.cut || length3(jump) > kClothTeleport;
        for (int i = 0; i < 3; ++i)
            s.root[i] = base.position[i];
        if (snap) {
            s.clock = 0.0;
            if (!effective.freeze || !s.valid) {
                for (std::size_t n = 0; n < count; ++n) {
                    s.hold[n] = s.segment[n] = Quat{};
                    for (int i = 0; i < 3; ++i) {
                        s.position[n * 3 + i] = s.target[n * 3 + i];
                        s.velocity[n * 3 + i] = 0.0f;
                    }
                }
                for (int k = 0; k < kClothSettleSteps; ++k)
                    integrate(solve, effective, environment, kClothSubstep);
            }
            s.valid = true;
            ++s.snaps;
        } else if (!effective.freeze) {
            const float dt = std::clamp(step.dt, 0.0f, kClothMaxStep);
            if (dt > 0.0f) {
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
                    integrate(solve, effective, environment, dt / float(steps));
            }
        }
        s.last_target.assign(s.target.begin(), s.target.end());
        replay(solve);
        drape(solve);
        if (rig.sheet_nodes)
            sheet_turns(solve);
        if (effective.freeze)
            s.settled = true;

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
            out.rotation = quat_normalize(quat_multiply(s.turn[n], s.rest_rot[n]));
            out.scale = s.rest_scale[n];
        }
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
        if (!rig.jiggle_entries.empty()) {
            const float jdt = snap             ? -1.0f
                              : effective.freeze ? 0.0f
                                                 : std::clamp(step.dt, 0.0f, kClothMaxStep);
            evaluate_jiggle_bones(rig, root, jdt, model, state, event_stiffness_scale,
                                  event_damping_scale);
        }
        return true;
    } catch (...) {
        state.reset();
        return false;
    }
}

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

bool fe_vec3(const s2::Kv3& v, float out[3]) noexcept {
    if (v.type != s2::Kv3::Type::Array || v.arr.size() < 3)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!fe_float(v.arr[std::size_t(i)], out[i]))
            return false;
    return true;
}

float fe_float_or(const s2::Kv3& v, float fallback = 0.0f) noexcept {
    float out = fallback;
    return fe_float(v, out) ? out : fallback;
}

std::uint32_t fe_u32(const s2::Kv3& v, std::uint32_t fallback = 0u) noexcept {
    if (v.type == s2::Kv3::Type::UInt)
        return std::uint32_t(v.u);
    if (v.type == s2::Kv3::Type::Int)
        return std::uint32_t(v.i);
    return fallback;
}

void fe_flatten_ints(const s2::Kv3& v, std::vector<std::int64_t>& out, std::size_t limit) {
    if (out.size() >= limit)
        return;
    if (v.type == s2::Kv3::Type::Array) {
        for (const s2::Kv3& item : v.arr) {
            if (out.size() >= limit)
                break;
            fe_flatten_ints(item, out, limit);
        }
    } else if (v.type == s2::Kv3::Type::Int || v.type == s2::Kv3::Type::UInt) {
        out.push_back(v.integer(-1));
    }
}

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
        return;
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

    // Authored global cloth physics scalars (windage, wind drag, gravity scale, air drag).
    if (fe_float(fe["m_flWindage"], result.windage))
        result.has_windage = true;
    if (fe_float(fe["m_flWindDrag"], result.wind_drag))
        result.has_wind_drag = true;
    if (fe_float(fe["m_flDefaultGravityScale"], result.default_gravity_scale))
        result.has_default_gravity_scale = true;
    if (fe_float(fe["m_flDefaultVelAirDrag"], result.default_vel_air_drag))
        result.has_default_vel_air_drag = true;
    if (fe_float(fe["m_flDefaultExpAirDrag"], result.default_exp_air_drag))
        result.has_default_exp_air_drag = true;

    // Anim stray radii (scalar + 4-lane SIMD blocks, deduplicated by node pair).
    std::unordered_set<std::uint32_t> seen_stray;
    for (const s2::Kv3& row : fe_array(fe, "m_AnimStrayRadii", kMaxFeRods).arr) {
        FeAnimStrayRadius sr;
        const s2::Kv3& nodes = row["nNode"];
        const bool ok = nodes.type == s2::Kv3::Type::Array && nodes.arr.size() >= 2 &&
                        fe_index(nodes.arr[0], count, sr.node[0]) &&
                        fe_index(nodes.arr[1], count, sr.node[1]) &&
                        fe_float(row["flMaxDist"], sr.max_dist) && sr.max_dist >= 0.0f;
        if (!ok) {
            ++result.skipped;
            continue;
        }
        sr.relaxation = std::clamp(fe_float_or(row["flRelaxationFactor"], 1.0f), 0.0f, 1.0f);
        const std::uint32_t key = (std::uint32_t(sr.node[0]) << 16) | sr.node[1];
        if (seen_stray.insert(key).second)
            result.anim_stray_radii.push_back(sr);
    }
    for (const s2::Kv3& row : fe_array(fe, "m_SimdAnimStrayRadii", kMaxFeRods).arr) {
        std::vector<std::int64_t> flat_nodes;
        fe_flatten_ints(row["nNode"], flat_nodes, 16);
        const s2::Kv3& max_dists = row["flMaxDist"];
        const s2::Kv3& relaxes = row["flRelaxationFactor"];
        if (flat_nodes.size() < 8 || max_dists.type != s2::Kv3::Type::Array) {
            ++result.skipped;
            continue;
        }
        for (std::size_t lane = 0; lane < 4 && lane < max_dists.arr.size(); ++lane) {
            const std::int64_t a = flat_nodes[lane];
            const std::int64_t b = flat_nodes[4 + lane];
            float md = 0.0f;
            if (a < 0 || std::uint64_t(a) >= count || b < 0 || std::uint64_t(b) >= count ||
                !fe_float(max_dists.arr[lane], md) || md < 0.0f)
                continue;
            FeAnimStrayRadius sr;
            sr.node[0] = std::uint16_t(a);
            sr.node[1] = std::uint16_t(b);
            sr.max_dist = md;
            sr.relaxation =
                (relaxes.type == s2::Kv3::Type::Array && lane < relaxes.arr.size())
                    ? std::clamp(fe_float_or(relaxes.arr[lane], 1.0f), 0.0f, 1.0f)
                    : 1.0f;
            const std::uint32_t key = (std::uint32_t(sr.node[0]) << 16) | sr.node[1];
            if (seen_stray.insert(key).second)
                result.anim_stray_radii.push_back(sr);
        }
    }

    // Node stray boxes.
    for (const s2::Kv3& row : fe_array(fe, "m_NodeStrayBoxes", kMaxFeRods).arr) {
        FeNodeStrayBox sb;
        const s2::Kv3& nodes = row["nNode"];
        const bool ok = nodes.type == s2::Kv3::Type::Array && nodes.arr.size() >= 2 &&
                        fe_index(nodes.arr[0], count, sb.node[0]) &&
                        fe_index(nodes.arr[1], count, sb.node[1]) &&
                        fe_vec3(row["vMin"], sb.min_v) && fe_vec3(row["vMax"], sb.max_v);
        if (!ok) {
            ++result.skipped;
            continue;
        }
        sb.flags = fe_u32(row["nFlags"], 0u);
        result.node_stray_boxes.push_back(sb);
    }

    // Tapered capsule stretch colliders (accept both singular & plural schema keys).
    for (const char* stretch_key : {"m_TaperedCapsuleStretches", "m_TaperedCapsuleStretch"}) {
        for (const s2::Kv3& row : fe_array(fe, stretch_key, 4096).arr) {
            FeTaperedCapsuleStretch tc;
            const s2::Kv3& nodes = row["nNode"];
            const s2::Kv3& rads = row["flRadius"];
            const bool ok = nodes.type == s2::Kv3::Type::Array && nodes.arr.size() >= 2 &&
                            rads.type == s2::Kv3::Type::Array && rads.arr.size() >= 2 &&
                            fe_index(nodes.arr[0], count, tc.node[0]) &&
                            fe_index(nodes.arr[1], count, tc.node[1]) &&
                            fe_float(rads.arr[0], tc.radius[0]) &&
                            fe_float(rads.arr[1], tc.radius[1]) && tc.radius[0] >= 0.0f &&
                            tc.radius[1] >= 0.0f && tc.radius[0] <= 1000.0f &&
                            tc.radius[1] <= 1000.0f;
            if (!ok) {
                ++result.skipped;
                continue;
            }
            tc.mask = std::uint16_t(
                std::clamp<std::int64_t>(row["nCollisionMask"].integer(0xFFFF), 0, 0xFFFF));
            result.tapered_capsule_stretches.push_back(tc);
        }
    }

    // SDF rigid colliders.
    constexpr std::size_t kMaxSdfVoxels = 1u << 18;  // 262,144 voxels cap per SDF
    for (const s2::Kv3& row : fe_array(fe, "m_SDFRigids", 256).arr) {
        FeSdfRigid sdf;
        const std::int64_t w = row["m_nWidth"].integer(0);
        const std::int64_t h = row["m_nHeight"].integer(0);
        const std::int64_t d = row["m_nDepth"].integer(0);
        const s2::Kv3& dists = row["m_Distances"];
        const bool dims_ok = w >= 2 && h >= 2 && d >= 2 && w <= 256 && h <= 256 && d <= 256 &&
                             std::uint64_t(w) * std::uint64_t(h) * std::uint64_t(d) <= kMaxSdfVoxels;
        const bool ok = dims_ok && fe_index(row["nNode"], count, sdf.control) &&
                        fe_vec3(row["vLocalMin"], sdf.local_min) &&
                        fe_vec3(row["vLocalMax"], sdf.local_max) &&
                        dists.type == s2::Kv3::Type::Array &&
                        dists.arr.size() == std::size_t(w * h * d);
        if (!ok) {
            ++result.skipped;
            continue;
        }
        sdf.width = std::uint32_t(w);
        sdf.height = std::uint32_t(h);
        sdf.depth = std::uint32_t(d);
        sdf.bounciness = fe_float_or(row["flBounciness"], 0.0f);
        sdf.mask = std::uint16_t(
            std::clamp<std::int64_t>(row["nCollisionMask"].integer(0xFFFF), 0, 0xFFFF));
        const std::int64_t map = row["nVertexMapIndex"].integer(0xFFFF);
        if (map != 0xFFFF)
            sdf.nodes = fe_vertex_map(fe, map, count, std::size_t(fixed));
        sdf.distances.reserve(dists.arr.size());
        bool valid_vals = true;
        for (const s2::Kv3& dv : dists.arr) {
            float val = 0.0f;
            if (!fe_float(dv, val)) {
                valid_vals = false;
                break;
            }
            sdf.distances.push_back(val);
        }
        if (!valid_vals) {
            ++result.skipped;
            continue;
        }
        result.sdf_rigids.push_back(std::move(sdf));
    }

    // Self-collision layers.
    for (const s2::Kv3& row : fe_array(fe, "m_SelfCollisionLayers", 256).arr) {
        FeSelfCollisionLayer layer;
        layer.name = row["m_Name"].str().substr(0, 128);
        layer.parent_reaction = fe_float_or(row["m_flParentReaction"], 0.0f);
        layer.flags = fe_u32(row["m_nFlags"], 0u);
        const s2::Kv3& nodes = row["m_Nodes"];
        if (nodes.type == s2::Kv3::Type::Array) {
            for (const s2::Kv3& item : nodes.arr) {
                std::uint16_t ni = 0;
                if (fe_index(item, count, ni))
                    layer.nodes.push_back(ni);
            }
        }
        const s2::Kv3& ends = row["m_nEndIdx"];
        if (ends.type == s2::Kv3::Type::Array) {
            for (const s2::Kv3& item : ends.arr)
                layer.end_idx.push_back(fe_u32(item, 0u));
        }
        if (!layer.nodes.empty())
            result.self_collision_layers.push_back(std::move(layer));
    }

    // Per-dynamic-node aerodynamic wind bases.
    for (const s2::Kv3& row : fe_array(fe, "m_DynNodeWindBases", kMaxFeControls).arr) {
        FeWindBase wb{};
        const bool ok = fe_index(row["nNodeX0"], count, wb.x0) &&
                        fe_index(row["nNodeX1"], count, wb.x1) &&
                        fe_index(row["nNodeY0"], count, wb.y0) &&
                        fe_index(row["nNodeY1"], count, wb.y1);
        result.dyn_node_wind_bases.push_back(ok ? wb : FeWindBase{});
    }

    // Jiggle bones (FeIndexedJiggleBone / CFeJiggleBone).
    for (const s2::Kv3& row : fe_array(fe, "m_JiggleBones", 1024).arr) {
        const std::uint32_t raw_node = fe_u32(row["m_nNode"], 0xFFFFFFFFu);
        const std::uint32_t raw_parent = fe_u32(row["m_nJiggleParent"], 0xFFFFFFFFu);
        const s2::Kv3& jb = row["m_jiggleBone"];
        if (raw_node >= count || jb.type != s2::Kv3::Type::Object) {
            ++result.skipped;
            continue;
        }
        FeIndexedJiggleBone entry;
        entry.node = int(raw_node);
        entry.jiggle_parent = raw_parent == 0xFFFFFFFFu ? -1 : int(raw_parent);
        FeJiggleBone& j = entry.jiggle;
        j.flags = fe_u32(jb["m_nFlags"], 0u);
        j.length = fe_float_or(jb["m_flLength"], 0.0f);
        j.tip_mass = fe_float_or(jb["m_flTipMass"], 0.0f);
        j.yaw_stiffness = fe_float_or(jb["m_flYawStiffness"], 0.0f);
        j.yaw_damping = fe_float_or(jb["m_flYawDamping"], 0.0f);
        j.pitch_stiffness = fe_float_or(jb["m_flPitchStiffness"], 0.0f);
        j.pitch_damping = fe_float_or(jb["m_flPitchDamping"], 0.0f);
        j.along_stiffness = fe_float_or(jb["m_flAlongStiffness"], 0.0f);
        j.along_damping = fe_float_or(jb["m_flAlongDamping"], 0.0f);
        j.angle_limit = fe_float_or(jb["m_flAngleLimit"], 0.0f);
        j.min_yaw = fe_float_or(jb["m_flMinYaw"], 0.0f);
        j.max_yaw = fe_float_or(jb["m_flMaxYaw"], 0.0f);
        j.yaw_friction = fe_float_or(jb["m_flYawFriction"], 0.0f);
        j.yaw_bounce = fe_float_or(jb["m_flYawBounce"], 0.0f);
        j.min_pitch = fe_float_or(jb["m_flMinPitch"], 0.0f);
        j.max_pitch = fe_float_or(jb["m_flMaxPitch"], 0.0f);
        j.pitch_friction = fe_float_or(jb["m_flPitchFriction"], 0.0f);
        j.pitch_bounce = fe_float_or(jb["m_flPitchBounce"], 0.0f);
        j.base_mass = fe_float_or(jb["m_flBaseMass"], 0.0f);
        j.base_stiffness = fe_float_or(jb["m_flBaseStiffness"], 0.0f);
        j.base_damping = fe_float_or(jb["m_flBaseDamping"], 0.0f);
        j.base_min_left = fe_float_or(jb["m_flBaseMinLeft"], 0.0f);
        j.base_max_left = fe_float_or(jb["m_flBaseMaxLeft"], 0.0f);
        j.base_left_friction = fe_float_or(jb["m_flBaseLeftFriction"], 0.0f);
        j.base_min_up = fe_float_or(jb["m_flBaseMinUp"], 0.0f);
        j.base_max_up = fe_float_or(jb["m_flBaseMaxUp"], 0.0f);
        j.base_up_friction = fe_float_or(jb["m_flBaseUpFriction"], 0.0f);
        j.base_min_forward = fe_float_or(jb["m_flBaseMinForward"], 0.0f);
        j.base_max_forward = fe_float_or(jb["m_flBaseMaxForward"], 0.0f);
        j.base_forward_friction = fe_float_or(jb["m_flBaseForwardFriction"], 0.0f);
        j.radius0 = fe_float_or(jb["m_flRadius0"], 0.0f);
        j.radius1 = fe_float_or(jb["m_flRadius1"], 0.0f);
        fe_vec3(jb["m_vPoint0"], j.point0);
        fe_vec3(jb["m_vPoint1"], j.point1);
        j.collision_mask = std::int32_t(jb["m_nCollisionMask"].integer(0));
        result.jiggle_bones.push_back(entry);
    }

    out = std::move(result);
}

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

}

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

}
