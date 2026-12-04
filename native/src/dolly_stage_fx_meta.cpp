#include "dolly_stage_fx_meta.hpp"

#include "dolly_source2_kv3.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace dolly::stage_fx {
namespace {

namespace s2 = source2;
using Kv3 = s2::Kv3;

// How the effect uses control points 1..3.
struct Uses {
    bool positional[4]{};    // a position, direction, transform or written CP
    bool size[4][3]{};       // component read as a size (radius, distance, scale)
    bool other[4][3]{};      // component read as anything else (a duration, a count)
};

bool is_int(const Kv3& v) noexcept {
    return v.type == Kv3::Type::Int || v.type == Kv3::Type::UInt;
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return out;
}

bool contains(std::string_view haystack, std::string_view needle) noexcept {
    return haystack.find(needle) != std::string_view::npos;
}

// A member naming a control point index: "...ControlPoint..." or a "CP"
// token ("m_nCP1", "m_nScaleCP", "m_nCPInput", "m_nControlPointNumber"),
// never "CPU" or a count ("NumControlPoints", "CPCount").
bool cp_key(std::string_view key) {
    if (contains(key, "Count"))
        return false;
    for (std::size_t at = key.find("Num"); at != std::string_view::npos;
         at = key.find("Num", at + 1)) {
        if (key.compare(at, 6, "Number") != 0)
            return false;
    }
    if (contains(lower(key), "controlpoint"))
        return true;
    for (std::size_t at = key.find("CP"); at != std::string_view::npos; at = key.find("CP", at + 1))
        if (at + 2 >= key.size() || key[at + 2] != 'U')
            return true;
    return false;
}

void mark(Uses& uses, std::int64_t cp) noexcept {
    if (cp >= 1 && cp <= 3)
        uses.positional[cp] = true;
}

void mark_range(Uses& uses, std::int64_t first, std::int64_t last) noexcept {
    for (std::int64_t cp = 1; cp <= 3; ++cp)
        if (cp >= first && cp <= last)
            uses.positional[cp] = true;
}

void mark_all(Uses& uses) noexcept {
    for (int cp = 1; cp <= 3; ++cp)
        uses.positional[cp] = true;
}

// Operators whose control point member defaults to 1..3 (or to a value no
// stock file shows explicitly): an omitted member is a use of that point.
// Compiled particles omit members equal to their schema default.
struct Implicit {
    const char* cls;
    const char* key;
    int cp;  // 0: unknown default, treated as every point
};
constexpr Implicit kImplicit[] = {
    {"C_OP_SetSingleControlPointPosition", "m_nCP1", 1},
    {"C_OP_SetControlPointPositions", "m_nCP1", 1},
    {"C_OP_SetControlPointPositions", "m_nCP2", 2},
    {"C_OP_SetControlPointPositions", "m_nCP3", 3},
    {"C_OP_SetControlPointToPlayer", "m_nCP1", 1},
    {"C_OP_SetRandomControlPointPosition", "m_nCP1", 1},
    {"C_OP_SetRandomControlPointPosition", "m_nCP2", 0},
    {"C_OP_SetControlPointOrientation", "m_nCP", 1},
    {"C_OP_SetControlPointToVectorExpression", "m_nOutputCP", 0},
    {"C_OP_SetControlPointFieldToScalarExpression", "m_nOutputCP", 0},
    {"C_OP_SetCPOrientationToPointAtCP", "m_nInputCP", 0},
    {"C_OP_SetCPOrientationToPointAtCP", "m_nOutputCP", 0},
    {"C_OP_SetCPOrientationToDirection", "m_nOutputControlPoint", 0},
    {"C_OP_SetControlPointToCenter", "m_nCP1", 0},
    {"C_OP_SetControlPointToHand", "m_nCP1", 0},
    {"C_OP_SetControlPointToHMD", "m_nCP1", 0},
    {"C_OP_SetControlPointToImpactPoint", "m_nCPOut", 0},
    {"C_OP_SetControlPointToWaterSurface", "m_nDestCP", 0},
    {"C_OP_SetControlPointRotation", "m_nCP", 0},
    {"C_OP_SetControlPointOrientationToCPVelocity", "m_nCPOutput", 0},
    {"C_OP_SetControlPointPositionToRandomActiveCP", "m_nCP1", 0},
    {"C_OP_SetControlPointFromObjectScale", "m_nCPOutput", 0},
    {"C_OP_SetCPtoVector", "m_nCPInput", 0},
    {"C_OP_DistanceBetweenCPsToCP", "m_nStartCP", 0},
    {"C_OP_DistanceBetweenCPsToCP", "m_nEndCP", 0},
    {"C_OP_DistanceBetweenCPsToCP", "m_nOutputCP", 0},
    {"C_OP_RemapCPtoCP", "m_nOutputControlPoint", 0},
    {"C_OP_RemapSpeedtoCP", "m_nOutControlPointNumber", 0},
    {"C_OP_RemapVectortoCP", "m_nOutControlPointNumber", 0},
    {"C_OP_ForceControlPointStub", "m_ControlPoint", 0},
    {"C_OP_ControlpointLight", "m_nControlPoint1", 0},
    {"C_OP_CPOffsetToPercentageBetweenCPs", "m_nStartCP", 0},
    {"C_OP_CPOffsetToPercentageBetweenCPs", "m_nEndCP", 0},
    {"C_OP_LightningSnapshotGenerator", "m_nCPEndPnt", 0},
    {"C_INIT_MoveBetweenPoints", "m_nEndControlPointNumber", 0},
    {"C_OP_DistanceBetweenCPs", "m_nEndCP", 1},
    {"C_OP_PercentageBetweenCPs", "m_nEndCP", 1},
    {"C_OP_PercentageBetweenCPsVector", "m_nEndCP", 1},
};

// Operators that read a control point's components as numbers through a
// member (not a float input): C_*_RemapCPtoScalar reads m_nField of
// m_nCPInput into m_nFieldOutput.
bool remap_cp_to_scalar(std::string_view cls) noexcept {
    return cls == "C_INIT_RemapCPtoScalar" || cls == "C_OP_RemapCPtoScalar";
}

// Whether a float input under operator member `key` sizes something.
bool size_member(std::string_view key) {
    const std::string k = lower(key);
    for (const char* word : {"radius", "scale", "distance", "dist", "size", "length", "width",
                             "height", "spacing"})
        if (contains(k, word))
            return true;
    return false;
}

// The particle attribute a float-writing operator outputs (3 = radius).
constexpr std::int64_t kRadiusField = 3;
std::int64_t output_field(const Kv3& op, std::string_view cls) {
    for (const char* key : {"m_nOutputField", "m_nFieldOutput"})
        if (const Kv3* field = op.find(key))
            return is_int(*field) ? field->integer() : -1;
    // Omitted: the schema default, the radius for the float writers.
    if (cls == "C_INIT_InitFloat" || cls == "C_OP_SetFloat" || cls == "C_OP_LerpScalar" ||
        cls == "C_OP_LerpEndCapScalar" || cls == "C_INIT_RemapCPtoScalar" ||
        cls == "C_OP_RemapCPtoScalar")
        return kRadiusField;
    return -1;
}

struct Context {
    std::string_view cls;  // the operator's class
    const Kv3* op = nullptr;
    std::string_view member;  // the operator member this value sits under
};

bool sizes(const Context& ctx) {
    if (ctx.member == "m_InputValue" || ctx.member == "m_flInputValue")
        return ctx.op && output_field(*ctx.op, ctx.cls) == kRadiusField;
    return size_member(ctx.member);
}

void numeric(Uses& uses, std::int64_t cp, std::int64_t component, bool size) noexcept {
    if (cp < 1 || cp > 3)
        return;
    if (component < 0 || component > 2) {
        uses.positional[cp] = true;
        return;
    }
    (size ? uses.size : uses.other)[cp][component] = true;
}

std::int64_t member_int(const Kv3& node, const char* key, std::int64_t fallback) {
    const Kv3* v = node.find(key);
    return v && is_int(*v) ? v->integer() : fallback;
}

void scan(const Kv3& node, const Context& ctx, Uses& uses, int depth);

void scan_members(const Kv3& node, const Context& ctx, Uses& uses, int depth, bool cp_ints) {
    for (const auto& [key, value] : node.obj) {
        if (cp_ints && is_int(value) && cp_key(key)) {
            mark(uses, value.integer());
            continue;
        }
        if (cp_ints && value.type == Kv3::Type::Array && cp_key(key)) {
            for (const Kv3& item : value.arr)
                if (is_int(item))
                    mark(uses, item.integer());
        }
        if (value.type == Kv3::Type::Object || value.type == Kv3::Type::Array)
            scan(value, ctx, uses, depth + 1);
    }
}

void scan_operator(const Kv3& node, std::string_view cls, Uses& uses, int depth) {
    for (const Implicit& rule : kImplicit)
        if (cls == rule.cls && !node.find(rule.key)) {
            if (rule.cp)
                mark(uses, rule.cp);
            else
                mark_all(uses);
        }
    if (remap_cp_to_scalar(cls)) {
        const std::int64_t cp = member_int(node, "m_nCPInput", 0);
        numeric(uses, cp, member_int(node, "m_nField", 0),
                output_field(node, cls) == kRadiusField);
    }
    for (const auto& [key, value] : node.obj) {
        if (remap_cp_to_scalar(cls) && key == "m_nCPInput")
            continue;
        if (is_int(value) && cp_key(key)) {
            mark(uses, value.integer());
            continue;
        }
        if (value.type == Kv3::Type::Array && cp_key(key))
            for (const Kv3& item : value.arr)
                if (is_int(item))
                    mark(uses, item.integer());
        if (value.type == Kv3::Type::Object || value.type == Kv3::Type::Array)
            scan(value, Context{cls, &node, key}, uses, depth + 1);
    }
}

void scan(const Kv3& node, const Context& ctx, Uses& uses, int depth) {
    if (depth > 48)
        return mark_all(uses);
    if (node.type == Kv3::Type::Array) {
        for (const Kv3& item : node.arr)
            scan(item, ctx, uses, depth + 1);
        return;
    }
    if (node.type != Kv3::Type::Object)
        return;
    if (const Kv3* cls = node.find("_class"); cls && cls->type == Kv3::Type::String) {
        scan_operator(node, cls->s, uses, depth);
        return;
    }
    const Kv3* type = node.find("m_nType");
    if (!type || type->type != Kv3::Type::String) {
        // A plain struct (path parameters, a transform input at its default
        // type): every control point member is a position.
        scan_members(node, ctx, uses, depth, true);
        return;
    }
    const std::string& t = type->s;
    const std::int64_t cp = member_int(node, "m_nControlPoint", 0);
    if (t.rfind("PF_TYPE_", 0) == 0) {
        // A float input: only the control point and snapshot types read a point.
        if (t == "PF_TYPE_CONTROL_POINT_COMPONENT")
            numeric(uses, cp, member_int(node, "m_nVectorComponent", 0), sizes(ctx));
        else if (contains(t, "CONTROL_POINT") || contains(t, "SNAPSHOT"))
            mark(uses, cp);
        scan_members(node, ctx, uses, depth, false);
        return;
    }
    if (t.rfind("PVEC_TYPE_", 0) == 0) {
        // A vector input: a CP value reads all three components as numbers;
        // every other CP type reads a position or a direction.
        if (t == "PVEC_TYPE_CP_VALUE") {
            for (int component = 0; component < 3; ++component)
                numeric(uses, cp, component, sizes(ctx));
        } else if (contains(t, "_CP_") || contains(t, "CONTROL_POINT")) {
            mark(uses, cp);
            if (contains(t, "DELTA"))
                mark(uses, member_int(node, "m_nDeltaControlPoint", 0));
        }
        scan_members(node, ctx, uses, depth, false);
        return;
    }
    if (t.rfind("PT_TYPE_", 0) == 0 || t.rfind("PM_TYPE_", 0) == 0) {
        // A transform or model input: any control point it names is a place.
        if (contains(t, "CONTROL_POINT")) {
            mark(uses, cp);
            if (contains(t, "RANGE"))
                mark_range(uses, cp, member_int(node, "m_nControlPointRangeMax", cp));
        }
        scan_members(node, ctx, uses, depth, false);
        return;
    }
    // Any other typed input: unknown, so every control point member counts.
    scan_members(node, ctx, uses, depth, true);
}

// Scans one definition's operators (not its preview configuration or its
// child list), then its children.
struct Walker {
    const ParticleTree& child;
    Uses uses;
    std::size_t files = 0;
    bool incomplete = false;
    std::string why;

    void definition(const Kv3& root, int depth) {
        if (++files > kSpecMaxFiles || depth > kSpecMaxDepth) {
            incomplete = true;
            why = "too many child effects";
            return;
        }
        if (root.type != Kv3::Type::Object) {
            incomplete = true;
            why = "a definition is not an object";
            return;
        }
        for (const auto& [key, value] : root.obj) {
            if (key == "m_controlPointConfigurations" || key == "m_Children")
                continue;
            if (is_int(value) && cp_key(key))
                mark(uses, value.integer());
            else if (value.type == Kv3::Type::Object || value.type == Kv3::Type::Array)
                scan(value, Context{"CParticleSystemDefinition", &root, key}, uses, 0);
        }
        const Kv3& children = root["m_Children"];
        if (children.type != Kv3::Type::Array)
            return;
        for (const Kv3& entry : children.arr) {
            if (const Kv3* disabled = entry.find("m_bDisableChild");
                disabled && disabled->type == Kv3::Type::Bool && disabled->b)
                continue;
            if (const Kv3* endcap = entry.find("m_bEndCap");
                endcap && endcap->type == Kv3::Type::Bool && endcap->b)
                continue;
            const std::string& ref = entry["m_ChildRef"].str();
            if (ref.empty())
                continue;
            const Kv3* tree = child ? child(ref) : nullptr;
            if (!tree) {
                incomplete = true;
                why = "child " + ref + " could not be read";
                return;
            }
            definition(*tree, depth + 1);
            if (incomplete)
                return;
        }
    }
};

// The authored preview drivers of the top-level definition: the "preview"
// configuration, else the first one.
const Kv3* preview_drivers(const Kv3& root) {
    const Kv3& configs = root["m_controlPointConfigurations"];
    if (configs.type != Kv3::Type::Array || configs.arr.empty())
        return nullptr;
    const Kv3* chosen = &configs.arr.front();
    for (const Kv3& config : configs.arr)
        if (config["m_name"].str() == "preview") {
            chosen = &config;
            break;
        }
    const Kv3* drivers = chosen->find("m_drivers");
    return drivers && drivers->type == Kv3::Type::Array ? drivers : nullptr;
}

// A driver that places control point `cp` at a world offset: its value is
// the offset itself, the authored number.
bool world_value(const Kv3& drivers, int cp, float out[3]) {
    bool found = false;
    for (const Kv3& driver : drivers.arr) {
        if (member_int(driver, "m_iControlPoint", 0) != cp)
            continue;
        if (found)
            return false;  // driven twice: ambiguous
        found = true;
        if (driver["m_iAttachType"].str() != "PATTACH_WORLDORIGIN")
            return false;
        if (!driver["m_attachmentName"].str().empty())
            return false;
        const Kv3& offset = driver["m_vecOffset"];
        if (offset.type != Kv3::Type::Array || offset.arr.size() != 3)
            return false;
        for (int axis = 0; axis < 3; ++axis) {
            const Kv3& item = offset.arr[std::size_t(axis)];
            if (item.type != Kv3::Type::Double && !is_int(item))
                return false;
            out[axis] = float(item.number());
            if (!std::isfinite(out[axis]) || std::fabs(out[axis]) > kCp1Max * 4.0f)
                return false;
        }
    }
    return found;
}

}  // namespace

SizeSpec size_spec_from_tree(const source2::Kv3& root, const ParticleTree& child,
                             std::string* why) noexcept {
    const auto say = [&](std::string text) {
        if (why)
            *why = std::move(text);
    };
    try {
        const Kv3* drivers = preview_drivers(root);
        if (!drivers) {
            say("no authored control point values");
            return {};
        }
        Walker walker{child, {}, 0, false, {}};
        walker.definition(root, 0);
        if (walker.incomplete) {
            say(walker.why);
            return {};
        }
        std::string reasons;
        for (int cp = 1; cp <= 3; ++cp) {
            float base[3]{};
            const std::string name = "CP" + std::to_string(cp);
            if (walker.uses.positional[cp]) {
                reasons += name + " is a place; ";
                continue;
            }
            if (!world_value(*drivers, cp, base)) {
                reasons += name + " has no authored value; ";
                continue;
            }
            std::uint32_t axes = 0;
            for (int axis = 0; axis < 3; ++axis)
                if (walker.uses.size[cp][axis] && !walker.uses.other[cp][axis] &&
                    base[axis] > 0.0f)
                    axes |= 1u << axis;
            if (!axes) {
                reasons += name + " is not read as a size alone; ";
                continue;
            }
            SizeSpec spec;
            spec.resizable = true;
            spec.cp_index = cp;
            std::memcpy(spec.base_value, base, sizeof(base));
            spec.scale_axes = axes;
            say("CP" + std::to_string(cp) + " sizes");
            return spec;
        }
        if (reasons.size() >= 2)
            reasons.resize(reasons.size() - 2);
        say(reasons);
    } catch (...) {
        say("the definition could not be read");
    }
    return {};
}

bool load_size_spec(const std::uint8_t* data, std::size_t size, const ParticleReader& read,
                    SizeSpec& out, std::string* why) noexcept {
    try {
        if (!data || size < 16)
            return false;
        const auto decode = [](std::vector<std::uint8_t> bytes) -> std::unique_ptr<Kv3> {
            s2::CompiledResource resource(std::move(bytes));
            const s2::ResourceBlock* block = resource.find_block("DATA");
            if (!block)
                return nullptr;
            s2::Kv3Doc doc = resource.decode_kv3_block(*block, false);
            return std::make_unique<Kv3>(std::move(doc.root));
        };
        const std::unique_ptr<Kv3> root = decode(std::vector<std::uint8_t>(data, data + size));
        if (!root || root->type != Kv3::Type::Object ||
            (*root)["_class"].str() != "CParticleSystemDefinition")
            return false;
        // Children decoded once each, owned here for the walk.
        std::unordered_map<std::string, std::unique_ptr<Kv3>> loaded;
        const ParticleTree child = [&](const std::string& path) -> const Kv3* {
            std::string key = lower(path);
            for (char& ch : key)
                if (ch == '\\')
                    ch = '/';
            if (const auto it = loaded.find(key); it != loaded.end())
                return it->second.get();
            if (!read || loaded.size() >= kSpecMaxFiles)
                return nullptr;
            std::vector<std::uint8_t> bytes;
            std::unique_ptr<Kv3> tree;
            try {
                if (read(key + "_c", bytes))
                    tree = decode(std::move(bytes));
            } catch (...) {
                tree.reset();
            }
            const Kv3* result = tree.get();
            loaded.emplace(key, std::move(tree));
            return result;
        };
        out = size_spec_from_tree(*root, child, why);
        return true;
    } catch (...) {
        if (why)
            *why = "the definition could not be read";
    }
    return false;
}

}  // namespace dolly::stage_fx

namespace dolly::stage_fx {
namespace {

void json_string(std::string& out, const std::string& text) {
    out.push_back('"');
    for (const char raw : text) {
        const auto ch = static_cast<unsigned char>(raw);
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (ch < 0x20) {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", unsigned(ch));
                out += escaped;
            } else {
                out.push_back(raw);
            }
        }
    }
    out.push_back('"');
}

// One KV3 value as JSON (blobs and non-finite numbers become null).
bool json_value(std::string& out, const source2::Kv3& value, int depth) {
    using Type = source2::Kv3::Type;
    if (depth > 64 || out.size() > kResourceJsonMax)
        return false;
    char number[40];
    switch (value.type) {
    case Type::Bool:
        out += value.b ? "true" : "false";
        return true;
    case Type::Int:
        std::snprintf(number, sizeof(number), "%lld", static_cast<long long>(value.i));
        out += number;
        return true;
    case Type::UInt:
        std::snprintf(number, sizeof(number), "%llu", static_cast<unsigned long long>(value.u));
        out += number;
        return true;
    case Type::Double:
        if (!std::isfinite(value.d)) {
            out += "null";
            return true;
        }
        std::snprintf(number, sizeof(number), "%.9g", value.d);
        out += number;
        return true;
    case Type::String:
        json_string(out, value.s);
        return true;
    case Type::Array:
        out.push_back('[');
        for (std::size_t i = 0; i < value.arr.size(); ++i) {
            if (i)
                out.push_back(',');
            if (!json_value(out, value.arr[i], depth + 1))
                return false;
        }
        out.push_back(']');
        return true;
    case Type::Object:
        out.push_back('{');
        for (std::size_t i = 0; i < value.obj.size(); ++i) {
            if (i)
                out.push_back(',');
            json_string(out, value.obj[i].first);
            out.push_back(':');
            if (!json_value(out, value.obj[i].second, depth + 1))
                return false;
        }
        out.push_back('}');
        return true;
    default:
        out += "null";
        return true;
    }
}

}  // namespace

bool resource_json(const std::uint8_t* data, std::size_t size, const char block[4],
                   std::uint32_t index, std::string& out) noexcept {
    try {
        out.clear();
        if (!data || size < 16 || !block || size > kResourceBytesMax)
            return false;
        source2::CompiledResource resource(std::vector<std::uint8_t>(data, data + size));
        const std::uint32_t want = std::uint32_t(std::uint8_t(block[0])) |
                                   (std::uint32_t(std::uint8_t(block[1])) << 8) |
                                   (std::uint32_t(std::uint8_t(block[2])) << 16) |
                                   (std::uint32_t(std::uint8_t(block[3])) << 24);
        std::uint32_t seen = 0;
        for (const auto& candidate : resource.blocks()) {
            if (candidate.type != want || candidate.size == 0)
                continue;
            if (seen++ != index)
                continue;
            const source2::Kv3Doc doc = resource.decode_kv3_block(candidate, false);
            std::string text;
            if (!json_value(text, doc.root, 0) || text.size() > kResourceJsonMax)
                return false;
            out = std::move(text);
            return true;
        }
    } catch (...) {
    }
    out.clear();
    return false;
}

}  // namespace dolly::stage_fx

DOLLY_STAGE_FX_EXPORT long long dolly_resource_kv3_json(const std::uint8_t* data,
                                                        std::size_t size, const char* block,
                                                        std::uint32_t index, char* out,
                                                        std::size_t capacity) noexcept {
    std::string text;
    if (!block || std::strlen(block) != 4 ||
        !dolly::stage_fx::resource_json(data, size, block, index, text))
        return -1;
    if (out && text.size() < capacity) {
        std::memcpy(out, text.data(), text.size());
        out[text.size()] = '\0';
    }
    return static_cast<long long>(text.size());
}
