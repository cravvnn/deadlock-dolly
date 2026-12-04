#include "dolly_rig_constraints.hpp"

#include "dolly_source2_kv3.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <utility>

namespace dolly::rig {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTau = 2.0f * kPi;
// The engine's "close enough to skip" thresholds (weights, offsets, deltas).
constexpr float kWeightEpsilon = 1e-4f;
constexpr float kNearPosition = 1e-4f;
constexpr float kNearRotation = 0.1f;

bool finite(float value) noexcept { return std::isfinite(value); }

char lower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }

bool same_name(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i]))
            return false;
    return true;
}

// ----- small vector / quaternion helpers -------------------------------------

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

Vec3 vec(const float v[3]) noexcept { return {v[0], v[1], v[2]}; }
Vec3 add(Vec3 a, Vec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 scale(Vec3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float length(Vec3 a) noexcept { return std::sqrt(dot(a, a)); }

Vec3 rotate(const Quat& q, Vec3 v) noexcept {
    const float in[3] = {v.x, v.y, v.z};
    float out[3]{};
    quat_rotate(q, in, out);
    return {out[0], out[1], out[2]};
}

Vec3 position(const BoneTransform& t) noexcept { return vec(t.position); }
void set_position(BoneTransform& t, Vec3 p) noexcept {
    t.position[0] = p.x;
    t.position[1] = p.y;
    t.position[2] = p.z;
}

float qdot(const Quat& a, const Quat& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}
Quat negate(const Quat& q) noexcept { return {-q.x, -q.y, -q.z, -q.w}; }
bool unit(const Quat& q, float tolerance = 1e-3f) noexcept {
    const float n = std::sqrt(qdot(q, q));
    return finite(n) && std::abs(n - 1.0f) <= tolerance;
}
bool finite_quat(const Quat& q) noexcept {
    return finite(q.x) && finite(q.y) && finite(q.z) && finite(q.w);
}

// A rotation the engine treats as identity: every vector part within 0.1 and
// w within 0.1 of +/-1.
bool near_identity_rotation(const Quat& q) noexcept {
    return std::abs(q.x) <= kNearRotation && std::abs(q.y) <= kNearRotation &&
           std::abs(q.z) <= kNearRotation &&
           std::min(std::abs(q.w - 1.0f), std::abs(q.w + 1.0f)) <= kNearRotation;
}

Quat axis_quat(int axis, float radians) noexcept {
    Quat q{};
    const float s = std::sin(radians * 0.5f);
    q.w = std::cos(radians * 0.5f);
    if (axis == 0)
        q.x = s;
    else if (axis == 1)
        q.y = s;
    else
        q.z = s;
    return q;
}

// Uniform-scale CTransform inverse: concat(inverse(t), t) is the identity.
BoneTransform inverse(const BoneTransform& t) noexcept {
    BoneTransform out{};
    out.rotation = quat_conjugate(quat_normalize(t.rotation));
    out.scale = 1.0f / t.scale;
    set_position(out, scale(rotate(out.rotation, position(t)), -out.scale));
    return out;
}

bool finite_transform(const BoneTransform& t) noexcept {
    return finite(t.position[0]) && finite(t.position[1]) && finite(t.position[2]) &&
           finite(t.scale) && t.scale > 0.0f && finite_quat(t.rotation);
}

// ----- MurmurHash2 string token ------------------------------------------------

}  // namespace

std::uint32_t bone_hash(std::string_view name) noexcept {
    constexpr std::uint32_t kM = 0x5bd1e995u;
    const std::size_t size = name.size();
    std::uint32_t h = 0x31415926u ^ std::uint32_t(size);
    std::size_t at = 0;
    const auto byte = [&name](std::size_t i) { return std::uint32_t(std::uint8_t(lower(name[i]))); };
    while (at + 4 <= size) {
        std::uint32_t k = byte(at) | (byte(at + 1) << 8) | (byte(at + 2) << 16) | (byte(at + 3) << 24);
        k *= kM;
        k ^= k >> 24;
        k *= kM;
        h = (h * kM) ^ k;
        at += 4;
    }
    const std::size_t rest = size - at;
    if (rest) {
        if (rest >= 3)
            h ^= byte(at + 2) << 16;
        if (rest >= 2)
            h ^= byte(at + 1) << 8;
        h ^= byte(at);
        h *= kM;
    }
    h ^= h >> 13;
    h *= kM;
    h ^= h >> 15;
    return h;
}

// ----- KV3 text --------------------------------------------------------------------

namespace {

struct TextNode {
    enum class Kind : std::uint8_t { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<TextNode> items;
    std::vector<std::pair<std::string, TextNode>> members;

    const TextNode* find(std::string_view key) const noexcept {
        if (kind != Kind::Object)
            return nullptr;
        for (const auto& member : members)
            if (member.first == key)
                return &member.second;
        return nullptr;
    }
};

class TextParser {
public:
    explicit TextParser(std::string_view text) : text_(text) {}

    bool parse(TextNode& root, std::string& error) {
        skip_space();
        if (!parse_value(root, 0)) {
            error = error_.empty() ? "malformed KV3 text" : error_;
            return false;
        }
        skip_space();
        if (failed_ || at_ != text_.size()) {
            error = error_.empty() ? "trailing KV3 text" : error_;
            return false;
        }
        return true;
    }

private:
    bool fail(const char* message) {
        if (!failed_) {
            failed_ = true;
            error_ = std::string(message) + " at offset " + std::to_string(at_);
        }
        return false;
    }

    bool more() const noexcept { return at_ < text_.size(); }
    char peek(std::size_t ahead = 0) const noexcept {
        return at_ + ahead < text_.size() ? text_[at_ + ahead] : '\0';
    }
    bool starts(std::string_view word) const noexcept {
        return text_.substr(at_, word.size()) == word;
    }

    void skip_space() {
        while (more() && !failed_) {
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++at_;
            } else if (starts("//")) {
                while (more() && peek() != '\n')
                    ++at_;
            } else if (starts("/*")) {
                const auto end = text_.find("*/", at_ + 2);
                if (end == std::string_view::npos) {
                    fail("unterminated comment");
                    return;
                }
                at_ = end + 2;
            } else if (starts("<!--")) {
                const auto end = text_.find("-->", at_ + 4);
                if (end == std::string_view::npos) {
                    fail("unterminated header");
                    return;
                }
                at_ = end + 3;
            } else {
                return;
            }
        }
    }

    static bool ident_start(char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    }
    static bool ident_char(char c) noexcept {
        return ident_start(c) || (c >= '0' && c <= '9') || c == '.' || c == '$' || c == '-' ||
               c == '|';
    }

    bool identifier(std::string& out) {
        const std::size_t start = at_;
        if (!more() || !(ident_start(peek()) || peek() == '$'))
            return false;
        while (more() && ident_char(peek()))
            ++at_;
        out.assign(text_.substr(start, at_ - start));
        return out.size() <= 256;
    }

    bool quoted(std::string& out) {
        if (starts("\"\"\"")) {
            const auto end = text_.find("\"\"\"", at_ + 3);
            if (end == std::string_view::npos)
                return fail("unterminated multi-line string");
            out.assign(text_.substr(at_ + 3, end - at_ - 3));
            at_ = end + 3;
            return true;
        }
        ++at_;  // opening quote
        out.clear();
        while (more()) {
            const char c = peek();
            if (c == '"') {
                ++at_;
                return true;
            }
            if (c == '\n')
                return fail("newline in string");
            if (c == '\\') {
                const char next = peek(1);
                out.push_back(next == 'n' ? '\n' : next == 't' ? '\t' : next);
                at_ += 2;
                continue;
            }
            out.push_back(c);
            ++at_;
            if (out.size() > kMaxKeyValueText)
                return fail("string too long");
        }
        return fail("unterminated string");
    }

    bool count_node() {
        if (++nodes_ > kMaxTextNodes)
            return fail("too many KV3 nodes");
        return true;
    }

    bool parse_value(TextNode& out, std::size_t depth) {
        if (depth > kMaxTextDepth)
            return fail("KV3 text nested too deep");
        if (!count_node())
            return false;
        skip_space();
        if (failed_ || !more())
            return fail("missing value");
        const char c = peek();
        if (c == '{')
            return parse_object(out, depth);
        if (c == '[')
            return parse_array(out, depth);
        if (c == '"') {
            out.kind = TextNode::Kind::String;
            return quoted(out.text);
        }
        if (c == '#' && peek(1) == '[') {
            // Binary blob: kept as its hex text, never interpreted.
            const auto end = text_.find(']', at_);
            if (end == std::string_view::npos)
                return fail("unterminated blob");
            out.kind = TextNode::Kind::String;
            at_ = end + 1;
            return true;
        }
        if (c == '-' || c == '+' || c == '.' || (c >= '0' && c <= '9'))
            return parse_number(out);
        std::string word;
        if (!identifier(word))
            return fail("unexpected character");
        if (more() && peek() == ':') {
            // A flagged value: resource:"...", subclass:{...}.
            ++at_;
            return parse_value(out, depth + 1);
        }
        if (word == "true" || word == "false") {
            out.kind = TextNode::Kind::Bool;
            out.boolean = word == "true";
        } else if (word == "null") {
            out.kind = TextNode::Kind::Null;
        } else {
            // Bare word (an enum written unquoted): a string.
            out.kind = TextNode::Kind::String;
            out.text = std::move(word);
        }
        return true;
    }

    bool parse_number(TextNode& out) {
        const std::size_t start = at_;
        if (peek() == '+')
            ++at_;
        while (more()) {
            const char c = peek();
            if ((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == 'e' ||
                c == 'E')
                ++at_;
            else
                break;
        }
        std::string_view token = text_.substr(start, at_ - start);
        if (!token.empty() && token.front() == '+')
            token.remove_prefix(1);
        double value = 0.0;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
        if (result.ec != std::errc() || result.ptr != token.data() + token.size() ||
            !std::isfinite(value))
            return fail("bad number");
        out.kind = TextNode::Kind::Number;
        out.number = value;
        return true;
    }

    bool parse_array(TextNode& out, std::size_t depth) {
        ++at_;
        out.kind = TextNode::Kind::Array;
        while (true) {
            skip_space();
            if (failed_ || !more())
                return fail("unterminated array");
            if (peek() == ']') {
                ++at_;
                return true;
            }
            out.items.emplace_back();
            if (!parse_value(out.items.back(), depth + 1))
                return false;
            skip_space();
            if (more() && peek() == ',')
                ++at_;
        }
    }

    bool parse_object(TextNode& out, std::size_t depth) {
        ++at_;
        out.kind = TextNode::Kind::Object;
        while (true) {
            skip_space();
            if (failed_ || !more())
                return fail("unterminated object");
            if (peek() == '}') {
                ++at_;
                return true;
            }
            std::string key;
            if (peek() == '"') {
                if (!quoted(key))
                    return false;
            } else if (!identifier(key)) {
                return fail("bad key");
            }
            skip_space();
            if (!more() || peek() != '=')
                return fail("missing '='");
            ++at_;
            out.members.emplace_back(std::move(key), TextNode{});
            if (!parse_value(out.members.back().second, depth + 1))
                return false;
            skip_space();
            if (more() && peek() == ',')
                ++at_;
        }
    }

    std::string_view text_;
    std::size_t at_ = 0;
    std::size_t nodes_ = 0;
    bool failed_ = false;
    std::string error_;
};

bool read_number(const TextNode* node, double& out) noexcept {
    if (!node)
        return false;
    if (node->kind == TextNode::Kind::Number) {
        out = node->number;
        return true;
    }
    if (node->kind == TextNode::Kind::Bool) {
        out = node->boolean ? 1.0 : 0.0;
        return true;
    }
    return false;
}

bool read_float(const TextNode* node, float& out) noexcept {
    double value = 0.0;
    if (!read_number(node, value) || !std::isfinite(value) || std::abs(value) > 1e30)
        return false;
    out = float(value);
    return true;
}

bool read_floats(const TextNode* node, float* out, std::size_t count) noexcept {
    if (!node || node->kind != TextNode::Kind::Array || node->items.size() != count)
        return false;
    for (std::size_t i = 0; i < count; ++i)
        if (!read_float(&node->items[i], out[i]))
            return false;
    return true;
}

bool read_quat(const TextNode* node, Quat& out) noexcept {
    float v[4]{};
    if (!read_floats(node, v, 4))
        return false;
    const Quat q{v[0], v[1], v[2], v[3]};
    if (!unit(q, 1e-2f))
        return false;
    out = quat_normalize(q);
    return true;
}

bool read_int(const TextNode* node, int lo, int hi, int& out) noexcept {
    double value = 0.0;
    if (!read_number(node, value) || value != std::floor(value) || value < lo || value > hi)
        return false;
    out = int(value);
    return true;
}

bool read_bool(const TextNode* node, bool fallback) noexcept {
    if (!node)
        return fallback;
    if (node->kind == TextNode::Kind::Bool)
        return node->boolean;
    if (node->kind == TextNode::Kind::Number)
        return node->number != 0.0;
    return fallback;
}

const std::string* read_string(const TextNode* node) noexcept {
    return node && node->kind == TextNode::Kind::String ? &node->text : nullptr;
}

// One slave or target record. `target` records carry the offset.
bool read_bone(const TextNode& node, bool target, ConstraintBone& out) {
    if (node.kind != TextNode::Kind::Object)
        return false;
    if (const std::string* name = read_string(node.find("m_sName")))
        out.name = *name;
    if (out.name.size() > 256)
        return false;
    if (!out.name.empty()) {
        out.hash = bone_hash(out.name);
    } else {
        double hash = 0.0;
        if (!read_number(node.find("m_nBoneHash"), hash) || hash < 0.0 || hash > 4294967295.0 ||
            hash != std::floor(hash))
            return false;
        out.hash = std::uint32_t(hash);
    }
    if (!read_float(node.find("m_flWeight"), out.weight))
        return false;
    out.attachment = read_bool(node.find("m_bIsAttachment"), false);
    if (target) {
        const TextNode* q = node.find("m_qOffset");
        const TextNode* p = node.find("m_vOffset");
        if (q && !read_quat(q, out.offset_rotation))
            return false;
        if (p && !read_floats(p, out.offset_position, 3))
            return false;
    }
    return true;
}

// One BoneConstraintList entry: 1 parsed, 0 unknown class, -1 malformed.
int read_def(const TextNode& node, ConstraintDef& out) {
    if (node.kind != TextNode::Kind::Object)
        return -1;
    const std::string* cls = read_string(node.find("_class"));
    if (!cls)
        return -1;
    std::size_t kind = 0;
    while (kind < std::size_t(ConstraintKind::Count) && *cls != kConstraintClass[kind])
        ++kind;
    if (kind == std::size_t(ConstraintKind::Count))
        return 0;
    out.kind = ConstraintKind(kind);
    const TextNode* slaves = node.find("m_slaves");
    const TextNode* targets = node.find("m_targets");
    if (!slaves || slaves->kind != TextNode::Kind::Array || slaves->items.size() != 1 || !targets ||
        targets->kind != TextNode::Kind::Array || targets->items.empty() ||
        targets->items.size() > 2)
        return -1;
    if (!read_bone(slaves->items[0], false, out.slave))
        return -1;
    for (const TextNode& item : targets->items) {
        ConstraintBone target;
        if (!read_bone(item, true, target))
            return -1;
        out.targets.push_back(std::move(target));
    }
    switch (out.kind) {
    case ConstraintKind::TiltTwist:
        if (!read_int(node.find("m_nTargetAxis"), 0, 2, out.target_axis) ||
            !read_int(node.find("m_nSlaveAxis"), 0, 2, out.slave_axis))
            return -1;
        break;
    case ConstraintKind::Aim: {
        if (!read_int(node.find("m_nUpType"), 0, 3, out.up_type))
            return -1;
        if (const TextNode* up = node.find("m_vUpVector"))
            if (!read_floats(up, out.up_vector, 3))
                return -1;
        if (const TextNode* offset = node.find("m_qAimOffset"))
            if (!read_quat(offset, out.aim_offset))
                return -1;
        break;
    }
    default:
        break;
    }
    return 1;
}

}  // namespace

bool parse_constraint_text(std::string_view text, ConstraintList& out, std::string* error) {
    std::string message;
    try {
        if (text.size() > kMaxKeyValueText) {
            message = "key-value text too large";
        } else {
            ConstraintList result;
            TextNode root;
            TextParser parser(text);
            if (!text.empty() && text.find_first_not_of(" \t\r\n") != std::string_view::npos &&
                !parser.parse(root, message)) {
                if (error)
                    *error = message;
                return false;
            }
            if (const TextNode* list = root.find("BoneConstraintList")) {
                result.has_list = true;
                if (list->kind != TextNode::Kind::Array) {
                    message = "BoneConstraintList is not an array";
                } else {
                    for (const TextNode& item : list->items) {
                        if (result.defs.size() >= kMaxConstraints) {
                            ++result.malformed;
                            continue;
                        }
                        ConstraintDef def;
                        const int read = read_def(item, def);
                        if (read > 0)
                            result.defs.push_back(std::move(def));
                        else if (read == 0)
                            ++result.unknown;
                        else
                            ++result.malformed;
                    }
                }
            }
            if (message.empty()) {
                out = std::move(result);
                return true;
            }
        }
    } catch (const std::exception& e) {
        message = e.what();
    } catch (...) {
        message = "KV3 text parse failed";
    }
    if (error)
        *error = message;
    return false;
}

// ----- compiled model --------------------------------------------------------------

namespace {

namespace s2 = dolly::source2;

bool kv3_floats(const s2::Kv3& node, float* out, std::size_t count) noexcept {
    if (node.type != s2::Kv3::Type::Array || node.arr.size() != count)
        return false;
    for (std::size_t i = 0; i < count; ++i) {
        const double v = node.arr[i].number(std::numeric_limits<double>::quiet_NaN());
        if (!std::isfinite(v))
            return false;
        out[i] = float(v);
    }
    return true;
}

bool read_skeleton(const s2::Kv3& node, Skeleton& out) {
    const s2::Kv3& names = node["m_boneName"];
    const s2::Kv3& parents = node["m_nParent"];
    const s2::Kv3& positions = node["m_bonePosParent"];
    const s2::Kv3& rotations = node["m_boneRotParent"];
    const s2::Kv3& scales = node["m_boneScaleParent"];
    const std::size_t count = names.arr.size();
    if (names.type != s2::Kv3::Type::Array || !count || count > kMaxBones ||
        parents.arr.size() != count || positions.arr.size() != count ||
        rotations.arr.size() != count)
        return false;
    Skeleton skeleton;
    skeleton.names.reserve(count);
    skeleton.parents.resize(count);
    skeleton.bind_local.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        skeleton.names.push_back(names.arr[i].str());
        const std::int64_t parent = parents.arr[i].integer(-2);
        if (parent < -1 || parent >= std::int64_t(i))
            return false;
        skeleton.parents[i] = std::int16_t(parent);
        BoneTransform& local = skeleton.bind_local[i];
        float q[4]{};
        if (!kv3_floats(positions.arr[i], local.position, 3) || !kv3_floats(rotations.arr[i], q, 4))
            return false;
        local.rotation = {q[0], q[1], q[2], q[3]};
        local.scale = scales.arr.size() == count ? float(scales.arr[i].number(1.0)) : 1.0f;
    }
    if (!valid_skeleton(skeleton))
        return false;
    out = std::move(skeleton);
    return true;
}

// Single-influence attachments of one m_attachments array (entries either
// {key, value} pairs or the attachment objects themselves).
void read_attachments(const s2::Kv3& list, std::vector<ModelAttachment>& out) {
    if (list.type != s2::Kv3::Type::Array)
        return;
    for (const s2::Kv3& entry : list.arr) {
        const s2::Kv3& a = entry.find("value") ? entry["value"] : entry;
        if (a.type != s2::Kv3::Type::Object)
            continue;
        const std::string& name = a["m_name"].str();
        const s2::Kv3& influences = a["m_influenceNames"];
        const s2::Kv3& weights = a["m_influenceWeights"];
        if (name.empty() || a["m_nInfluences"].integer(0) != 1 ||
            a["m_bIgnoreRotation"].integer(0) != 0 || influences.arr.empty() ||
            influences.arr[0].str().empty() || weights.arr.empty() ||
            std::abs(weights.arr[0].number(0.0) - 1.0) > 1e-4)
            continue;
        bool root_transform = false;
        for (const s2::Kv3& flag : a["m_bInfluenceRootTransform"].arr)
            root_transform = root_transform || flag.integer(0) != 0;
        if (root_transform)
            continue;
        ModelAttachment out_attachment;
        out_attachment.name = name;
        out_attachment.hash = bone_hash(name);
        out_attachment.influence = influences.arr[0].str();
        float q[4]{};
        const s2::Kv3& rotations = a["m_vInfluenceRotations"];
        const s2::Kv3& offsets = a["m_vInfluenceOffsets"];
        if (rotations.arr.empty() || offsets.arr.empty() || !kv3_floats(rotations.arr[0], q, 4) ||
            !kv3_floats(offsets.arr[0], out_attachment.position, 3))
            continue;
        out_attachment.rotation = {q[0], q[1], q[2], q[3]};
        if (!unit(out_attachment.rotation, 1e-2f))
            continue;
        out_attachment.rotation = quat_normalize(out_attachment.rotation);
        out.push_back(std::move(out_attachment));
    }
}

const s2::ResourceBlock* next_block(const s2::CompiledResource& resource, const char tag[4],
                                    std::size_t& from) noexcept {
    const std::uint32_t want = std::uint32_t(std::uint8_t(tag[0])) |
                               (std::uint32_t(std::uint8_t(tag[1])) << 8) |
                               (std::uint32_t(std::uint8_t(tag[2])) << 16) |
                               (std::uint32_t(std::uint8_t(tag[3])) << 24);
    const auto& blocks = resource.blocks();
    for (; from < blocks.size(); ++from)
        if (blocks[from].type == want && blocks[from].size > 0)
            return &blocks[from++];
    return nullptr;
}

}  // namespace

bool load_model_resource(const std::uint8_t* data, std::size_t size, ModelResource& out,
                         std::string* error) {
    try {
        if (!data || size < 16)
            throw std::runtime_error("empty model resource");
        s2::CompiledResource resource(std::vector<std::uint8_t>(data, data + size));
        const s2::ResourceBlock* block = resource.find_block("DATA");
        if (!block)
            throw std::runtime_error("model has no DATA block");
        // Mesh and physics references are never read here.
        static const std::vector<std::string> kSkip = {
            "m_refMeshes", "m_refPhysicsData", "m_refPhysicsHitboxData", "m_refAnimGroups",
            "m_refSequenceGroups", "m_meshGroups", "m_materialGroups", "m_remappingTable",
            "m_remappingTableStarts", "m_boneFlexDrivers", "m_refLODGroupMasks",
            "m_refMeshGroupMasks", "m_refPhysGroupMasks", "m_lodGroupSwitchDistances"};
        const s2::Kv3Doc doc = resource.decode_kv3_block(*block, false, &kSkip);
        ModelResource result;
        if (!read_skeleton(doc.root["m_modelSkeleton"], result.skeleton))
            throw std::runtime_error("model skeleton is missing or invalid");
        const std::string& text = doc.root["m_modelInfo"]["m_keyValueText"].str();
        std::string message;
        if (!parse_constraint_text(text, result.constraints, &message))
            throw std::runtime_error("key-value text: " + message);
        bool wants_attachments = false;
        for (const auto& def : result.constraints.defs)
            for (const auto& target : def.targets)
                wants_attachments = wants_attachments || target.attachment;
        // Every model's attachments are read: the muzzle sockets come from
        // them even when no constraint names one.
        std::vector<ModelAttachment> attachments;
        read_attachments(doc.root["m_attachments"], attachments);
        std::size_t from = 0;
        while (attachments.empty()) {
            const s2::ResourceBlock* mdat = next_block(resource, "MDAT", from);
            if (!mdat)
                break;
            try {
                const s2::Kv3Doc mesh = resource.decode_kv3_block(*mdat, false);
                read_attachments(mesh.root["m_attachments"], attachments);
            } catch (...) {
                // A mesh block that does not decode carries no attachments.
            }
        }
        pick_muzzles(attachments, result.constraints.muzzles);
        if (wants_attachments)
            result.constraints.attachments = std::move(attachments);
        out = std::move(result);
        return true;
    } catch (const std::exception& e) {
        if (error)
            *error = e.what();
    } catch (...) {
        if (error)
            *error = "model resource could not be read";
    }
    return false;
}

bool load_mesh_groups(const std::uint8_t* data, std::size_t size, MeshGroups& out,
                      std::string* error) {
    try {
        if (!data || size < 16)
            throw std::runtime_error("empty model resource");
        s2::CompiledResource resource(std::vector<std::uint8_t>(data, data + size));
        const s2::ResourceBlock* block = resource.find_block("DATA");
        if (!block)
            throw std::runtime_error("model has no DATA block");
        // Only the two appearance members are built.
        static const std::vector<std::string> kSkip = {
            "m_refMeshes", "m_refPhysicsData", "m_refPhysicsHitboxData", "m_refAnimGroups",
            "m_refSequenceGroups", "m_materialGroups", "m_remappingTable",
            "m_remappingTableStarts", "m_boneFlexDrivers", "m_refLODGroupMasks",
            "m_refMeshGroupMasks", "m_refPhysGroupMasks", "m_lodGroupSwitchDistances",
            "m_modelSkeleton", "m_modelInfo", "m_attachments", "m_refAnimIncludeModels",
            "m_AnimatedMaterialAttributes"};
        const s2::Kv3Doc doc = resource.decode_kv3_block(*block, false, &kSkip);
        MeshGroups result;
        const s2::Kv3& names = doc.root["m_meshGroups"];
        if (names.type == s2::Kv3::Type::Array) {
            for (const s2::Kv3& name : names.arr) {
                if (name.type != s2::Kv3::Type::String)
                    throw std::runtime_error("mesh group name is not a string");
                if (result.names.size() < 256)
                    result.names.push_back(name.s.substr(0, 64));
            }
        } else if (!names.is_null()) {
            throw std::runtime_error("m_meshGroups is not an array");
        }
        const s2::Kv3& mask = doc.root["m_nDefaultMeshGroupMask"];
        if (mask.type == s2::Kv3::Type::UInt)
            result.default_mask = mask.u;
        else if (mask.type == s2::Kv3::Type::Int)
            result.default_mask = std::uint64_t(mask.i);
        else if (!mask.is_null())
            throw std::runtime_error("m_nDefaultMeshGroupMask is not an integer");
        else
            result.default_mask = result.all_bits();
        result.valid = true;
        out = std::move(result);
        return true;
    } catch (const std::exception& e) {
        if (error)
            *error = e.what();
    } catch (...) {
        if (error)
            *error = "model resource could not be read";
    }
    return false;
}

// ----- fallback twists ---------------------------------------------------------------

namespace {

int find_bone(const Skeleton& skeleton, std::string_view name) noexcept {
    for (std::size_t i = 0; i < skeleton.size(); ++i)
        if (same_name(skeleton.names[i], name))
            return int(i);
    return -1;
}

}  // namespace

std::size_t add_fallback_twists(const Skeleton& skeleton, ConstraintList& list) {
    for (const auto& def : list.defs)
        if (def.kind == ConstraintKind::TiltTwist)
            return 0;
    if (!valid_skeleton(skeleton))
        return 0;
    std::vector<std::uint32_t> driven;
    for (const auto& def : list.defs)
        driven.push_back(def.slave.hash);
    struct Segment {
        const char* base;    // "arm_lower" (the segment bone, without side)
        const char* target;  // "hand" (the bone whose twist drives it)
        bool sided;
        float first, second, lone;  // _TWIST, _TWIST1, lone _TWIST weights
    };
    static constexpr Segment kSegments[] = {
        {"arm_lower", "hand", true, 0.5f, 1.0f, 0.5f},
        {"arm_upper", "arm_upper", true, -1.0f, -0.5f, -0.5f},
        {"leg_upper", "leg_upper", true, -1.0f, -0.5f, -0.5f},
        {"clavicle", "clavicle", true, -1.0f, -0.5f, -1.0f},
        {"neck_0", "head", false, 0.5f, 0.5f, 0.5f},
    };
    std::size_t added = 0;
    const auto add = [&](int slave, int target, float weight) {
        if (slave < 0 || target < 0)
            return;
        const std::uint32_t hash = bone_hash(skeleton.names[std::size_t(slave)]);
        if (std::find(driven.begin(), driven.end(), hash) != driven.end())
            return;
        ConstraintDef def;
        def.kind = ConstraintKind::TiltTwist;
        def.synthesized = true;
        def.slave.hash = hash;
        def.slave.name = skeleton.names[std::size_t(slave)];
        def.slave.weight = weight;
        def.slave_base = quat_normalize(skeleton.bind_local[std::size_t(slave)].rotation);
        ConstraintBone t;
        t.name = skeleton.names[std::size_t(target)];
        t.hash = bone_hash(t.name);
        const BoneTransform& local = skeleton.bind_local[std::size_t(target)];
        t.offset_rotation = quat_normalize(local.rotation);
        for (int axis = 0; axis < 3; ++axis)
            t.offset_position[axis] = local.position[axis];
        def.targets.push_back(std::move(t));
        list.defs.push_back(std::move(def));
        driven.push_back(hash);
        ++added;
    };
    for (const Segment& segment : kSegments) {
        static constexpr const char* kSides[] = {"_L", "_R", ""};
        const std::size_t first_side = segment.sided ? 0 : 2;
        const std::size_t last_side = segment.sided ? 2 : 3;
        for (std::size_t s = first_side; s < last_side; ++s) {
            const char* side = kSides[s];
            const std::string bone = std::string(segment.base) + side;
            const int segment_bone = find_bone(skeleton, bone);
            if (segment_bone < 0)
                continue;
            int target = find_bone(skeleton, std::string(segment.target) + side);
            // A forearm twist reads the hand under that forearm; the others read
            // the segment bone itself (its twist about its own parent).
            if (target < 0 || (target != segment_bone &&
                               skeleton.parents[std::size_t(target)] != segment_bone))
                continue;
            const int twist = find_bone(skeleton, bone + "_TWIST");
            const int twist1 = find_bone(skeleton, bone + "_TWIST1");
            const auto under = [&](int b) {
                return b >= 0 && skeleton.parents[std::size_t(b)] == segment_bone ? b : -1;
            };
            const int a = under(twist), b = under(twist1);
            if (a >= 0 && b >= 0) {
                add(a, target, segment.first);
                add(b, target, segment.second);
            } else if (a >= 0) {
                add(a, target, segment.lone);
            } else if (b >= 0) {
                add(b, target, segment.lone);
            }
            // The neck's counter-twist helper.
            if (!segment.sided) {
                const int notwist = under(find_bone(skeleton, bone + "_NOTWIST"));
                add(notwist, segment_bone, -1.0f);
            }
        }
    }
    return added;
}

// ----- binding -------------------------------------------------------------------

namespace {

struct Lookup {
    std::vector<std::pair<std::uint32_t, int>> bones;  // (hash, index) sorted
    explicit Lookup(const Skeleton& skeleton) {
        bones.reserve(skeleton.size());
        for (std::size_t i = 0; i < skeleton.size(); ++i)
            bones.emplace_back(bone_hash(skeleton.names[i]), int(i));
        // Stable: a (vanishingly rare) token collision resolves to the first bone.
        std::stable_sort(bones.begin(), bones.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    int find(std::uint32_t hash) const noexcept {
        const auto it = std::lower_bound(
            bones.begin(), bones.end(), hash,
            [](const std::pair<std::uint32_t, int>& entry, std::uint32_t value) {
                return entry.first < value;
            });
        return it != bones.end() && it->first == hash ? it->second : -1;
    }
};

bool bind_target(const ConstraintBone& record, const ConstraintList& list, const Lookup& lookup,
                 const Skeleton& skeleton, bool attachment_allowed, BoundTarget& out) {
    out = BoundTarget{};
    if (!finite(record.weight) || !finite_quat(record.offset_rotation) ||
        !finite(record.offset_position[0]) || !finite(record.offset_position[1]) ||
        !finite(record.offset_position[2]))
        return false;
    out.weight = record.weight;
    out.offset_rotation = quat_normalize(record.offset_rotation);
    for (int axis = 0; axis < 3; ++axis)
        out.offset_position[axis] = record.offset_position[axis];
    out.offset_identity = std::abs(out.offset_position[0]) <= kNearPosition &&
                          std::abs(out.offset_position[1]) <= kNearPosition &&
                          std::abs(out.offset_position[2]) <= kNearPosition &&
                          near_identity_rotation(out.offset_rotation);
    if (!record.attachment) {
        out.bone = lookup.find(record.hash);
        return out.bone >= 0;
    }
    if (!attachment_allowed)
        return false;
    for (const ModelAttachment& a : list.attachments) {
        if (a.hash != record.hash)
            continue;
        const int bone = find_bone(skeleton, a.influence);
        if (bone < 0)
            return false;
        out.bone = bone;
        out.attachment = true;
        for (int axis = 0; axis < 3; ++axis)
            out.attach_offset.position[axis] = a.position[axis];
        out.attach_offset.rotation = a.rotation;
        out.attach_offset.scale = 1.0f;
        // An attachment target always composes its authored offset.
        out.offset_identity = false;
        return true;
    }
    return false;
}

}  // namespace

namespace {

std::string lowered(std::string_view text) {
    std::string out(text);
    for (char& ch : out)
        ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

const ModelAttachment* attachment_named(const std::vector<ModelAttachment>& list,
                                        std::string_view name) {
    for (const ModelAttachment& item : list)
        if (lowered(item.name) == name)
            return &item;
    return nullptr;
}

void take_socket(const ModelAttachment* item, MuzzleSocket& out) {
    if (!item || item->influence.empty())
        return;
    out.valid = true;
    out.name = item->name;
    out.influence = item->influence;
    for (int axis = 0; axis < 3; ++axis)
        out.position[axis] = item->position[axis];
    out.rotation = item->rotation;
}

int bone_named(const Skeleton& skeleton, std::string_view name) {
    for (std::size_t bone = 0; bone < skeleton.size(); ++bone)
        if (lowered(skeleton.names[bone]) == name)
            return int(bone);
    return -1;
}

}  // namespace

void pick_muzzles(const std::vector<ModelAttachment>& attachments,
                  MuzzleSocket out[kMuzzleCount]) {
    for (std::size_t slot = 0; slot < kMuzzleCount; ++slot)
        out[slot] = MuzzleSocket{};
    static constexpr std::string_view kMain[] = {
        "muzzle_flash",     "muzzle_fx",      "muzzle_flash_r", "muzzle_flash_right",
        "muzzle_flash_top", "muzzle_flash_1", "muzzle_fx1",     "muzzle_flash_large"};
    static constexpr std::string_view kLeft[] = {"muzzle_flash_l", "muzzle_flash_left",
                                                 "muzzle_fx_l"};
    static constexpr std::string_view kRight[] = {"muzzle_flash_r", "muzzle_flash_right",
                                                  "muzzle_fx_r"};
    auto first = [&](const auto& names, MuzzleSocket& socket) {
        for (std::string_view name : names) {
            take_socket(attachment_named(attachments, name), socket);
            if (socket.valid)
                return;
        }
    };
    MuzzleSocket& main = out[std::size_t(Muzzle::Main)];
    first(kMain, main);
    for (std::size_t i = 0; !main.valid && i < attachments.size(); ++i)
        if (lowered(attachments[i].name).rfind("muzzle", 0) == 0)
            take_socket(&attachments[i], main);
    first(kLeft, out[std::size_t(Muzzle::Left)]);
    first(kRight, out[std::size_t(Muzzle::Right)]);
}

void bind_muzzles(const MuzzleSocket sockets[kMuzzleCount], const Skeleton& skeleton,
                  BoundMuzzle out[kMuzzleCount]) {
    for (std::size_t slot = 0; slot < kMuzzleCount; ++slot) {
        out[slot] = BoundMuzzle{};
        const MuzzleSocket& socket = sockets[slot];
        if (!socket.valid)
            continue;
        const int bone = bone_named(skeleton, lowered(socket.influence));
        if (bone < 0)
            continue;
        out[slot].bone = bone;
        out[slot].authored = true;
        for (int axis = 0; axis < 3; ++axis)
            out[slot].position[axis] = socket.position[axis];
        out[slot].rotation = socket.rotation;
    }
    static constexpr std::string_view kMainBones[] = {
        "muzzle_flash",  "muzzle_fx",     "weapontip", "weaponend", "gun_main_end",
        "weapon_bone_r", "weapon_hand_r", "weapon",    "gun"};
    static constexpr std::string_view kLeftBones[] = {"muzzle_fx_l", "weapon_hand_l",
                                                      "weapon_bone_l"};
    auto fallback = [&](const auto& names, BoundMuzzle& slot) {
        for (std::size_t i = 0; slot.bone < 0 && i < std::size(names); ++i)
            slot.bone = bone_named(skeleton, names[i]);
    };
    fallback(kMainBones, out[std::size_t(Muzzle::Main)]);
    fallback(kLeftBones, out[std::size_t(Muzzle::Left)]);
    if (out[std::size_t(Muzzle::Right)].bone < 0) {
        out[std::size_t(Muzzle::Right)] = out[std::size_t(Muzzle::Main)];
        out[std::size_t(Muzzle::Right)].authored = false;
    }
}

ConstraintRig bind_constraints(const ConstraintList& list, const Skeleton& skeleton) {
    ConstraintRig rig;
    if (!valid_skeleton(skeleton))
        return rig;
    bind_muzzles(list.muzzles, skeleton, rig.muzzles);
    const std::size_t count = skeleton.size();
    rig.bone_count = count;
    rig.constrained.assign(count, char(0));
    rig.unknown = list.unknown;
    rig.history_slots = std::uint32_t(std::min<std::size_t>(list.defs.size(), 0xFFFF));
    const Lookup lookup(skeleton);
    std::vector<char> inside(count, 0);
    for (std::size_t index = 0; index < list.defs.size() && index < 0xFFFF; ++index) {
        const ConstraintDef& def = list.defs[index];
        BoundConstraint c;
        c.kind = def.kind;
        c.source = std::uint16_t(index);
        bool ok = !def.slave.attachment && finite(def.slave.weight) && !def.targets.empty() &&
                  def.targets.size() <= 2;
        if (ok) {
            c.slave = lookup.find(def.slave.hash);
            ok = c.slave >= 0;
        }
        const std::size_t max_targets = def.kind == ConstraintKind::TiltTwist ? 1 : 2;
        ok = ok && def.targets.size() <= max_targets;
        const bool attachments = def.kind == ConstraintKind::Aim ||
                                 def.kind == ConstraintKind::Point ||
                                 def.kind == ConstraintKind::Orient;
        for (std::size_t t = 0; ok && t < def.targets.size(); ++t)
            ok = bind_target(def.targets[t], list, lookup, skeleton, attachments, c.targets[t]);
        if (ok) {
            c.target_count = std::uint8_t(def.targets.size());
            c.slave_weight = def.slave.weight;
            c.slave_parent = skeleton.parents[std::size_t(c.slave)];
            c.target_axis = def.target_axis;
            c.slave_axis = def.slave_axis;
            c.up_type = def.up_type;
            for (int axis = 0; axis < 3; ++axis)
                c.up_vector[axis] = def.up_vector[axis];
            c.aim_offset = quat_normalize(def.aim_offset);
            c.slave_base = quat_normalize(def.slave_base);
            ok = finite(c.up_vector[0]) && finite(c.up_vector[1]) && finite(c.up_vector[2]);
        }
        if (ok && def.kind == ConstraintKind::TiltTwist) {
            ok = c.target_axis >= 0 && c.target_axis <= 2 && c.slave_axis >= 0 &&
                 c.slave_axis <= 2 && !c.targets[0].attachment;
            c.target_parent = ok ? skeleton.parents[std::size_t(c.targets[0].bone)] : -1;
            c.inverse_offset = quat_conjugate(c.targets[0].offset_rotation);
        }
        if (ok && def.kind == ConstraintKind::Aim) {
            ok = c.slave_parent >= 0 && c.up_type >= 0 && c.up_type <= 3 &&
                 ((c.up_type != 0 && c.up_type != 2) || c.target_count == 2);
        }
        if (!ok) {
            ++rig.disabled;
            continue;
        }
        // The slave's subtree in the authored hierarchy (parents precede
        // children, so one forward pass marks it).
        std::fill(inside.begin(), inside.end(), char(0));
        inside[std::size_t(c.slave)] = 1;
        c.first = std::uint32_t(rig.descendants.size());
        for (std::size_t bone = std::size_t(c.slave) + 1; bone < count; ++bone) {
            const int parent = skeleton.parents[bone];
            if (parent >= 0 && inside[std::size_t(parent)]) {
                inside[bone] = 1;
                rig.descendants.push_back(int(bone));
            }
        }
        c.count = std::uint32_t(rig.descendants.size()) - c.first;
        rig.constrained[std::size_t(c.slave)] = 1;
        if (def.synthesized)
            ++rig.synthesized;
        rig.items.push_back(c);
    }
    return rig;
}

// ----- kernels ---------------------------------------------------------------------

float twist_angle(const Quat& rotation, int axis) noexcept {
    if (axis < 0 || axis > 2 || !finite_quat(rotation))
        return 0.0f;
    const Quat q = quat_normalize(rotation);
    // basis[i] = q * e_i: the rotated unit axes (rows), basis[i][j] its j part.
    float basis[3][3]{};
    for (int i = 0; i < 3; ++i) {
        float e[3]{};
        e[i] = 1.0f;
        quat_rotate(q, e, basis[i]);
    }
    const int one = (axis + 1) % 3, two = (axis + 2) % 3;
    const double rounded = std::floor(double(basis[axis][axis]) * 1e7 + 0.5) / 1e7;
    const double diagonal = std::clamp(rounded, -1.0, 1.0);
    const double tilt = std::acos(diagonal < 0.0 ? diagonal + 1.0 : 1.0 - diagonal);
    if (std::abs(tilt - double(kPi) * 0.5) > 1e-4) {
        double a = basis[axis][one], b = basis[axis][two];
        const double len = std::max(std::hypot(a, b), 1.17549435e-38);
        a /= len;
        b /= len;
        const double m1 = basis[one][axis], m2 = basis[two][axis];
        return float(std::atan2(m2 * a - m1 * b, -m1 * a - m2 * b));
    }
    if (std::abs(basis[one][one] - 1.0f) <= 1e-4f)
        return 0.0f;
    return float(std::atan2(double(basis[one][two]), double(basis[one][one])));
}

float continue_twist(float angle, const float* previous) noexcept {
    if (!finite(angle))
        return 0.0f;
    if (!previous || !finite(*previous))
        return angle;
    // Shortest turn from the previous angle, then keep the running angle
    // within one and a half turns so it never drifts.
    const float delta = std::remainder(angle - *previous, kTau);
    float result = *previous + delta;
    if (std::abs(result) > 1.5f * kTau)
        result = std::remainder(result, kTau);
    return result;
}

Quat constraint_slerp(const Quat& a, const Quat& b, float t) noexcept {
    // A cubic-corrected nlerp: within a hair of slerp, no trigonometry.
    const float d = qdot(a, b);
    const float x = std::abs(d);
    float ka = 3.5564498901367188f - 1.435189962387085f * x;
    ka = ka * x - 3.2451999187469482f;
    ka = ka * x + 1.090399980545044f;
    float kb = 0.21563799679279327f * x - 1.0602099895477295f;
    kb = kb * x + 0.8480129837989807f;
    const float half = t - 0.5f;
    const float u = (ka * half * half + kb) * (half * t * (t - 1.0f)) + t;
    const float sb = d > 0.0f ? u : -u;
    const Quat r{a.x * (1.0f - u) + b.x * sb, a.y * (1.0f - u) + b.y * sb,
                 a.z * (1.0f - u) + b.z * sb, a.w * (1.0f - u) + b.w * sb};
    const float len = std::sqrt(qdot(r, r));
    if (!(len > 0.0f) || !finite(len))
        return Quat{};
    return {r.x / len, r.y / len, r.z / len, r.w / len};
}

Quat two_target_average(const Quat& a, const Quat& b, float wa, float wb, float& total) noexcept {
    total = wa + wb;
    const float reciprocal = total > 0.0f ? 1.0f / total : 1.0f;
    double sum[4]{};
    const Quat inputs[2] = {a, b};
    const float weights[2] = {wa, wb};
    for (int k = 0; k < 2; ++k) {
        Quat q = inputs[k];
        if (std::signbit(qdot(q, inputs[0])))
            q = negate(q);
        const double vx = q.x, vy = q.y, vz = q.z, w = q.w;
        const double norm_sq = vx * vx + vy * vy + vz * vz + w * w;
        const double len = std::sqrt(vx * vx + vy * vy + vz * vz);
        double lx = 0, ly = 0, lz = 0;
        if (len >= 1e-5) {
            const double s = std::atan2(len, w) / len;
            lx = vx * s;
            ly = vy * s;
            lz = vz * s;
        } else if (w > 0.0) {
            lx = vx / w;
            ly = vy / w;
            lz = vz / w;
        } else if (w < 0.0) {
            // A negative identity: a half turn about the axis (or +Z).
            double ax = 0, ay = 0, az = 1;
            if (len > 0.0) {
                ax = vx / len;
                ay = vy / len;
                az = vz / len;
            }
            const double angle = double(kPi) - len / -w;
            lx = ax * angle;
            ly = ay * angle;
            lz = az * angle;
        }
        const double lw = norm_sq > 0.0 ? 0.5 * std::log(norm_sq) : 0.0;
        const double f = double(weights[k]) * reciprocal;
        sum[0] += lx * f;
        sum[1] += ly * f;
        sum[2] += lz * f;
        sum[3] += lw * f;
    }
    const double magnitude = std::exp(sum[3]);
    const double len = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
    double coefficient = 1.0, cosine = 1.0;
    if (len >= 1e-4) {
        coefficient = std::sin(len) / len;
        cosine = std::cos(len);
    }
    Quat out{float(sum[0] * coefficient * magnitude), float(sum[1] * coefficient * magnitude),
             float(sum[2] * coefficient * magnitude), float(cosine * magnitude)};
    return finite_quat(out) ? quat_normalize(out) : Quat{};
}

bool aim_look_rotation(const float forward_in[3], const float up_in[3], Quat& out) noexcept {
    const Vec3 forward = vec(forward_in), up = vec(up_in);
    const float fl = length(forward);
    if (!finite(fl) || fl < 1e-17f || fl > 1e17f)
        return false;
    const Vec3 direction = scale(forward, 1.0f / fl);
    Vec3 vertical = sub(up, scale(direction, dot(up, direction)));
    const float vl = length(vertical);
    if (!finite(vl) || vl < 1e-17f || vl > 1e17f)
        return false;
    vertical = scale(vertical, 1.0f / vl);
    Vec3 side = cross(direction, vertical);
    const float sl = length(side);
    if (!finite(sl) || sl < 1e-17f)
        return false;
    side = scale(side, 1.0f / sl);
    // Columns: X side, Y forward, Z up; m[row][col].
    const float m[3][3] = {{side.x, direction.x, vertical.x},
                           {side.y, direction.y, vertical.y},
                           {side.z, direction.z, vertical.z}};
    const float trace = m[0][0] + m[1][1] + m[2][2];
    Quat q{};
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, 0.25f * s};
    } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        const float s = std::sqrt(1.0f + m[0][0] - m[1][1] - m[2][2]) * 2.0f;
        q = {0.25f * s, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s, (m[2][1] - m[1][2]) / s};
    } else if (m[1][1] > m[2][2]) {
        const float s = std::sqrt(1.0f + m[1][1] - m[0][0] - m[2][2]) * 2.0f;
        q = {(m[0][1] + m[1][0]) / s, 0.25f * s, (m[1][2] + m[2][1]) / s, (m[0][2] - m[2][0]) / s};
    } else {
        const float s = std::sqrt(1.0f + m[2][2] - m[0][0] - m[1][1]) * 2.0f;
        q = {(m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, 0.25f * s, (m[1][0] - m[0][1]) / s};
    }
    if (!finite_quat(q))
        return false;
    out = quat_normalize(q);
    return true;
}

// ----- evaluation --------------------------------------------------------------------

namespace {

using Pose = std::vector<BoneTransform>;

// Turn the slave toward `target` (by target * slave weight) and carry its
// subtree with the change, about the slave's own position.
void orient_to(Pose& model, const ConstraintRig& rig, const BoundConstraint& c,
               const Quat& target, float target_weight, float slave_weight) {
    const float weight = target_weight * slave_weight;
    if (!finite(weight) || std::abs(weight) <= kWeightEpsilon)
        return;
    BoneTransform& bone = model[std::size_t(c.slave)];
    const Quat old = quat_normalize(bone.rotation);
    const Quat goal = quat_normalize(target);
    const Quat next =
        std::abs(weight - 1.0f) <= kWeightEpsilon ? goal : constraint_slerp(old, goal, weight);
    bone.rotation = next;
    if (!c.count)
        return;
    const Quat delta = quat_normalize(quat_multiply(next, quat_conjugate(old)));
    const Vec3 pivot = position(bone);
    const Vec3 shift = sub(pivot, rotate(delta, pivot));
    if (std::abs(shift.x) <= kNearPosition && std::abs(shift.y) <= kNearPosition &&
        std::abs(shift.z) <= kNearPosition && near_identity_rotation(delta))
        return;
    for (std::uint32_t i = 0; i < c.count; ++i) {
        BoneTransform& child = model[std::size_t(rig.descendants[c.first + i])];
        set_position(child, add(rotate(delta, position(child)), shift));
        child.rotation = quat_normalize(quat_multiply(delta, child.rotation));
    }
}

void move_to(Pose& model, const ConstraintRig& rig, const BoundConstraint& c, Vec3 target,
             float target_weight, float slave_weight) {
    const float weight = target_weight * slave_weight;
    if (!finite(weight) || std::abs(weight) <= kWeightEpsilon)
        return;
    BoneTransform& bone = model[std::size_t(c.slave)];
    const Vec3 old = position(bone);
    const Vec3 next =
        std::abs(weight - 1.0f) <= kWeightEpsilon ? target : add(old, scale(sub(target, old), weight));
    const Vec3 delta = sub(next, old);
    set_position(bone, next);
    if (std::abs(delta.x) <= kNearPosition && std::abs(delta.y) <= kNearPosition &&
        std::abs(delta.z) <= kNearPosition)
        return;
    for (std::uint32_t i = 0; i < c.count; ++i) {
        BoneTransform& child = model[std::size_t(rig.descendants[c.first + i])];
        set_position(child, add(position(child), delta));
    }
}

// A target's transform with its offset (and attachment offset) applied.
BoneTransform target_transform(const Pose& model, const BoundTarget& t, bool full) {
    BoneTransform result = model[std::size_t(t.bone)];
    result.rotation = quat_normalize(result.rotation);
    BoneTransform offset{};
    for (int axis = 0; axis < 3; ++axis)
        offset.position[axis] = t.offset_position[axis];
    offset.rotation = t.offset_rotation;
    if (t.attachment) {
        result = concat(result, t.attach_offset);
        return concat(result, offset);
    }
    if (t.offset_identity)
        return result;
    if (full)
        return concat(result, offset);
    set_position(result, add(position(result),
                             scale(rotate(result.rotation, vec(t.offset_position)), result.scale)));
    result.rotation = quat_normalize(quat_multiply(result.rotation, t.offset_rotation));
    return result;
}

void tilt_twist(Pose& model, const ConstraintRig& rig, const BoundConstraint& c,
                TwistHistory* history) {
    Quat local = quat_normalize(model[std::size_t(c.targets[0].bone)].rotation);
    if (c.target_parent >= 0)
        local = quat_multiply(quat_conjugate(quat_normalize(model[std::size_t(c.target_parent)].rotation)),
                              local);
    const float raw = twist_angle(quat_multiply(c.inverse_offset, local), c.target_axis);
    float angle = raw;
    if (history && c.source < history->angle.size()) {
        const bool known = history->valid[c.source] != 0;
        angle = continue_twist(raw, known ? &history->angle[c.source] : nullptr);
        history->angle[c.source] = angle;
        history->valid[c.source] = 1;
    }
    const float weighted = angle * c.slave_weight;
    Quat rotation = quat_multiply(c.slave_base, axis_quat(c.slave_axis, weighted));
    if (c.slave_parent >= 0)
        rotation = quat_multiply(quat_normalize(model[std::size_t(c.slave_parent)].rotation), rotation);
    orient_to(model, rig, c, rotation, 1.0f, 1.0f);
}

void orient(Pose& model, const ConstraintRig& rig, const BoundConstraint& c) {
    if (c.target_count == 1) {
        const BoneTransform t = target_transform(model, c.targets[0], false);
        orient_to(model, rig, c, t.rotation, c.targets[0].weight, c.slave_weight);
        return;
    }
    const BoneTransform a = target_transform(model, c.targets[0], false);
    const BoneTransform b = target_transform(model, c.targets[1], false);
    float total = 0.0f;
    const Quat mean =
        two_target_average(a.rotation, b.rotation, c.targets[0].weight, c.targets[1].weight, total);
    orient_to(model, rig, c, mean, total, c.slave_weight);
}

void point(Pose& model, const ConstraintRig& rig, const BoundConstraint& c) {
    if (c.target_count == 1) {
        const BoneTransform t = target_transform(model, c.targets[0], false);
        move_to(model, rig, c, position(t), c.targets[0].weight, c.slave_weight);
        return;
    }
    const BoneTransform a = target_transform(model, c.targets[0], false);
    const BoneTransform b = target_transform(model, c.targets[1], false);
    const float wa = c.targets[0].weight, wb = c.targets[1].weight;
    const float total = wa + wb;
    Vec3 target = add(scale(position(a), wa), scale(position(b), wb));
    if (total != 0.0f)
        target = scale(target, 1.0f / total);
    move_to(model, rig, c, target, total, c.slave_weight);
}

void parent(Pose& model, const ConstraintRig& rig, const BoundConstraint& c) {
    BoneTransform targets[2];
    float total = 0.0f;
    double ps[4]{};
    for (std::uint8_t t = 0; t < c.target_count; ++t) {
        targets[t] = target_transform(model, c.targets[t], true);
        const float w = c.targets[t].weight;
        total += w;
        ps[0] += double(targets[t].position[0]) * w;
        ps[1] += double(targets[t].position[1]) * w;
        ps[2] += double(targets[t].position[2]) * w;
        ps[3] += double(targets[t].scale) * w;
    }
    if (total > 0.0f)
        for (double& v : ps)
            v /= total;
    const float strength = total * c.slave_weight;
    if (!finite(strength) || std::abs(strength) <= kWeightEpsilon)
        return;
    BoneTransform goal{};
    goal.position[0] = float(ps[0]);
    goal.position[1] = float(ps[1]);
    goal.position[2] = float(ps[2]);
    goal.scale = float(ps[3]);
    if (c.target_count == 1) {
        goal.rotation = targets[0].rotation;
    } else {
        float unused = 0.0f;
        goal.rotation = two_target_average(targets[0].rotation, targets[1].rotation,
                                           c.targets[0].weight, c.targets[1].weight, unused);
    }
    BoneTransform& bone = model[std::size_t(c.slave)];
    const BoneTransform old = bone;
    BoneTransform next = goal;
    if (std::abs(strength - 1.0f) > kWeightEpsilon) {
        const float amount = c.slave_weight;
        const Quat aligned = std::signbit(qdot(old.rotation, goal.rotation)) ? negate(goal.rotation)
                                                                            : goal.rotation;
        Quat blended{aligned.x * amount + old.rotation.x * (1.0f - amount),
                     aligned.y * amount + old.rotation.y * (1.0f - amount),
                     aligned.z * amount + old.rotation.z * (1.0f - amount),
                     aligned.w * amount + old.rotation.w * (1.0f - amount)};
        next.rotation = quat_normalize(blended);
        for (int axis = 0; axis < 3; ++axis)
            next.position[axis] = old.position[axis] + amount * (goal.position[axis] - old.position[axis]);
        next.scale = old.scale + amount * (goal.scale - old.scale);
    }
    if (!finite_transform(next))
        return;
    const BoneTransform delta = concat(next, inverse(old));
    const bool near = std::abs(delta.position[0]) <= kNearPosition &&
                      std::abs(delta.position[1]) <= kNearPosition &&
                      std::abs(delta.position[2]) <= kNearPosition &&
                      std::abs(delta.scale - 1.0f) <= kNearPosition &&
                      near_identity_rotation(delta.rotation);
    if (!near)
        for (std::uint32_t i = 0; i < c.count; ++i) {
            BoneTransform& child = model[std::size_t(rig.descendants[c.first + i])];
            child = concat(delta, child);
        }
    bone = next;
}

void aim(Pose& model, const ConstraintRig& rig, const BoundConstraint& c) {
    const float weight = c.targets[0].weight * c.slave_weight;
    if (!finite(weight) || std::abs(weight) <= kWeightEpsilon)
        return;
    const BoneTransform aim_target = target_transform(model, c.targets[0], false);
    const BoneTransform& parent_model = model[std::size_t(c.slave_parent)];
    const Quat parent_rotation = quat_normalize(parent_model.rotation);
    const Quat parent_inverse = quat_conjugate(parent_rotation);
    const float inverse_scale = 1.0f / parent_model.scale;
    const auto to_local = [&](Vec3 p) {
        return scale(rotate(parent_inverse, sub(p, position(parent_model))), inverse_scale);
    };
    const Vec3 local_position = to_local(position(model[std::size_t(c.slave)]));
    const Vec3 local_target = to_local(position(aim_target));
    Vec3 up = vec(c.up_vector);
    if (c.up_type == 0 || c.up_type == 2) {
        const BoneTransform up_target = target_transform(model, c.targets[c.target_count - 1], false);
        if (c.up_type == 0) {
            up = rotate(quat_normalize(up_target.rotation), up);
        } else {
            const Vec3 world = position(model[std::size_t(c.slave)]);
            up = sub(position(up_target), world);
            const float ul = length(up);
            if (!(ul >= 1e-17f) || !finite(ul))
                return;
            up = scale(up, 1.0f / ul);
        }
    } else if (c.up_type == 3) {
        up = rotate(parent_rotation, up);
    }
    const Vec3 forward = sub(local_target, local_position);
    const Vec3 local_up = rotate(parent_inverse, up);
    const float f[3] = {forward.x, forward.y, forward.z};
    const float u[3] = {local_up.x, local_up.y, local_up.z};
    Quat look{};
    if (!aim_look_rotation(f, u, look))
        return;
    const Quat offset = qdot(look, c.aim_offset) < 0.0f ? negate(c.aim_offset) : c.aim_offset;
    const Quat local = quat_multiply(look, offset);
    const Quat aligned = qdot(parent_rotation, local) < 0.0f ? negate(local) : local;
    orient_to(model, rig, c, quat_multiply(parent_rotation, aligned), c.targets[0].weight,
              c.slave_weight);
}

}  // namespace

bool apply_constraints(const ConstraintRig& rig, std::vector<BoneTransform>& model,
                       TwistHistory* history) noexcept {
    if (rig.empty())
        return true;
    if (model.size() != rig.bone_count)
        return false;
    try {
        if (history && history->angle.size() != rig.history_slots) {
            history->angle.assign(rig.history_slots, 0.0f);
            history->valid.assign(rig.history_slots, char(0));
        }
        for (const BoneTransform& t : model)
            if (!finite_transform(t))
                return false;
        std::vector<BoneTransform> work(model);
        for (const BoundConstraint& c : rig.items) {
            switch (c.kind) {
            case ConstraintKind::TiltTwist:
                tilt_twist(work, rig, c, history);
                break;
            case ConstraintKind::Orient:
                orient(work, rig, c);
                break;
            case ConstraintKind::Aim:
                aim(work, rig, c);
                break;
            case ConstraintKind::Point:
                point(work, rig, c);
                break;
            case ConstraintKind::Parent:
                parent(work, rig, c);
                break;
            default:
                break;
            }
        }
        for (const BoneTransform& t : work)
            if (!finite_transform(t))
                return false;
        model.swap(work);
        return true;
    } catch (...) {
        return false;
    }
}

namespace {

bool identity_delta(const Quat& q) noexcept {
    return std::abs(q.x) < 1e-7f && std::abs(q.y) < 1e-7f && std::abs(q.z) < 1e-7f;
}

}  // namespace

bool solve_constrained(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                       const std::vector<Attachment>& attach, const ConstraintRig* rig,
                       TwistHistory* history, ConstrainedSolve& out, bool want_frames) {
    const bool active = rig && !rig->empty() && rig->fits(skeleton);
    if (!deltas.empty() && deltas.size() != skeleton.size())
        return false;
    // The user's own turns on constrained bones are held back from FK and
    // laid over the constraint's result.
    std::vector<int> layered;
    std::vector<Quat> held;
    if (active && !deltas.empty()) {
        for (std::size_t i = 0; i < deltas.size(); ++i)
            if (rig->constrained[i] && !identity_delta(deltas[i]))
                layered.push_back(int(i));
        if (!layered.empty()) {
            held = deltas;
            for (int bone : layered)
                held[std::size_t(bone)] = Quat{};
        }
    }
    ModelSolve solve;
    if (!solve_model(skeleton, layered.empty() ? deltas : held, attach, solve))
        return false;
    if (active)
        apply_constraints(*rig, solve.posed, history);
    const std::size_t count = solve.posed.size();
    for (int bone : layered) {
        // F = posedParent * inv(baseParent): the frame the delta turns about
        // (solve_model's conjugation); the world turn is F * D * inv(F).
        const int parent_bone = solve.parents[std::size_t(bone)];
        Quat frame{};
        if (parent_bone >= 0)
            frame = quat_normalize(
                quat_multiply(solve.posed[std::size_t(parent_bone)].rotation,
                              quat_conjugate(solve.base[std::size_t(parent_bone)].rotation)));
        const Quat turn = quat_normalize(quat_multiply(
            frame, quat_multiply(quat_normalize(deltas[std::size_t(bone)]), quat_conjugate(frame))));
        const Vec3 pivot = position(solve.posed[std::size_t(bone)]);
        const Vec3 shift = sub(pivot, rotate(turn, pivot));
        for (std::size_t other = 0; other < count; ++other) {
            // `other` in the subtree of `bone` (FK parents: carried accessories
            // follow their carrier).
            bool inside = int(other) == bone;
            int at = solve.parents[other];
            for (std::size_t steps = 0; !inside && at >= 0 && steps <= count; ++steps) {
                inside = at == bone;
                at = solve.parents[std::size_t(at)];
            }
            if (!inside)
                continue;
            BoneTransform& t = solve.posed[other];
            set_position(t, add(rotate(turn, position(t)), shift));
            t.rotation = quat_normalize(quat_multiply(turn, t.rotation));
        }
    }
    if (want_frames) {
        out.frames.assign(count, Quat{});
        for (std::size_t i = 0; i < count; ++i) {
            const int parent_bone = solve.parents[i];
            if (parent_bone >= 0)
                out.frames[i] = quat_normalize(
                    quat_multiply(solve.posed[std::size_t(parent_bone)].rotation,
                                  quat_conjugate(solve.base[std::size_t(parent_bone)].rotation)));
        }
    } else {
        out.frames.clear();
    }
    out.model.swap(solve.posed);
    return true;
}

bool solve_world_constrained(const Skeleton& skeleton, const std::vector<Quat>& deltas,
                             const std::vector<Attachment>& attach, const ConstraintRig* rig,
                             TwistHistory* history, const BoneTransform& root, Matrix3x4* out,
                             std::size_t out_count, std::vector<Quat>* frames) {
    if (!out || out_count < skeleton.size())
        return false;
    ConstrainedSolve solve;
    if (!solve_constrained(skeleton, deltas, attach, rig, history, solve, frames != nullptr))
        return false;
    BoneTransform base = root;
    base.rotation = quat_normalize(base.rotation);
    for (std::size_t i = 0; i < solve.model.size(); ++i)
        out[i] = to_matrix(concat(base, solve.model[i]));
    if (frames) {
        frames->resize(solve.frames.size());
        for (std::size_t i = 0; i < solve.frames.size(); ++i)
            (*frames)[i] = quat_normalize(quat_multiply(base.rotation, solve.frames[i]));
    }
    return true;
}

}  // namespace dolly::rig
