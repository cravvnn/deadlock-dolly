#include "dolly_scene_sandbox.hpp"
#include "dolly_source_axes.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace dolly::scene_sandbox {
namespace {
constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;
// CLightObjectDesc field offsets verified against client.dll + 0x22D58F0 / 0x22D69C0.
constexpr std::size_t kDescType = 0x00;
constexpr std::size_t kDescColorA = 0x04;
constexpr std::size_t kDescColorB = 0x10;
constexpr std::size_t kDescRange = 0x1C;
constexpr std::size_t kDescFalloff = 0x20;
constexpr std::size_t kDescAttenConst = 0x24;
constexpr std::size_t kDescAttenLinear = 0x28;
constexpr std::size_t kDescAttenQuad = 0x2C;
constexpr std::size_t kDescInnerCone = 0x30;
constexpr std::size_t kDescOuterCone = 0x34;
constexpr std::size_t kDescCookie = 0x38;
constexpr std::size_t kDescShadowStyle = 0x3C;
constexpr std::size_t kDescCastShadows = 0x3D;
constexpr std::size_t kDescDirectEnabled = 0x3E;
constexpr std::size_t kDescShadowPriority = 0x3F;
constexpr std::size_t kDescShadowBiasA = 0x68;
constexpr std::size_t kDescShadowBiasB = 0x6C;
constexpr std::size_t kDescBakeIndex = 0x70;
constexpr std::size_t kDescLayerMask = kLightDescShadowChannel;
constexpr std::size_t kDescWorldDirect = 0x76;
constexpr std::size_t kDescRenderDiffuse = 0x78;
constexpr std::size_t kDescRenderSpecular = 0x79;
constexpr std::size_t kDescRenderTransmissive = 0x7A;
constexpr std::size_t kDescLightEnabled = 0x7B;
constexpr std::size_t kDescIntensityScale = 0x90;
constexpr std::size_t kDescBrightness = 0x94;
constexpr std::size_t kDescPosition = 0x98;
constexpr std::size_t kDescDirection = 0xA4;
constexpr std::size_t kDescUp = 0xB0;
constexpr std::size_t kDescInnerCosine = 0xBC;
constexpr std::size_t kDescOuterCosine = 0xC0;
constexpr std::size_t kDescClampedCosine = 0xC4;
constexpr std::size_t kDescCosineScale = 0xC8;
constexpr std::size_t kDescRangeAtten = 0xCC;
constexpr std::size_t kDescFlags = 0xD0;
constexpr std::size_t kDescBoundsMins = 0xD4;
constexpr std::size_t kDescBoundsMaxs = 0xE0;
constexpr std::size_t kDescBasis = 0xF0;

void store_f32(unsigned char* base, std::size_t offset, float value) noexcept {
    std::memcpy(base + offset, &value, sizeof(value));
}
void store_u32(unsigned char* base, std::size_t offset, std::uint32_t value) noexcept {
    std::memcpy(base + offset, &value, sizeof(value));
}
void store_i32(unsigned char* base, std::size_t offset, std::int32_t value) noexcept {
    std::memcpy(base + offset, &value, sizeof(value));
}
void store_u8(unsigned char* base, std::size_t offset, std::uint8_t value) noexcept {
    base[offset] = value;
}
float load_f32(const unsigned char* base, std::size_t offset) noexcept {
    float value = 0;
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}
std::uint32_t load_u32(const unsigned char* base, std::size_t offset) noexcept {
    std::uint32_t value = 0;
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}
std::int32_t load_i32(const unsigned char* base, std::size_t offset) noexcept {
    std::int32_t value = 0;
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}

bool finite(float value) noexcept {
    return std::isfinite(value);
}
bool in_range(float value, float low, float high) noexcept {
    return finite(value) && value >= low && value <= high;
}
bool finite3(const float* value) noexcept {
    return finite(value[0]) && finite(value[1]) && finite(value[2]);
}

char lower_ascii(char value) noexcept {
    return value >= 'A' && value <= 'Z' ? char(value - 'A' + 'a') : value;
}
bool ends_with_ascii_case(std::string_view text, std::string_view suffix) noexcept {
    if (text.size() < suffix.size())
        return false;
    for (std::size_t index = 0; index < suffix.size(); ++index)
        if (lower_ascii(text[text.size() - suffix.size() + index]) != lower_ascii(suffix[index]))
            return false;
    return true;
}
bool starts_with_ascii_case(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size())
        return false;
    for (std::size_t index = 0; index < prefix.size(); ++index)
        if (lower_ascii(text[index]) != lower_ascii(prefix[index]))
            return false;
    return true;
}

bool derived_light(const SceneSandboxWireRow& row) noexcept {
    return row.library_index >= kFirstLightIndex && row.library_index <= kLastLightIndex;
}

// Store the row's model text into `out` after normalization. Lights never carry
// a model; a prop may be proxy-only (empty text), which the overlay draws. The
// exact published text is kept in `wire_model` for the thumbnail cache.
bool accept_model(const SceneSandboxWireRow& row, Item& out, const char** error) noexcept {
    if (!std::memchr(row.model, 0, sizeof(row.model))) {
        if (error)
            *error = "model is not NUL-terminated";
        return false;
    }
    const std::size_t length = std::strlen(row.model);
    if (!length)
        return true;
    if (derived_light(row))
        return true;  // a light cannot name a model; ignore the text
    if (!normalize_vmdl_source_path(std::string_view(row.model, length), out.model)) {
        if (error)
            *error = "model is not a stock models/.../*.vmdl path";
        return false;
    }
    std::memcpy(out.wire_model, row.model, length);
    return true;
}

bool same_transform(const LiveItem& live, const Item& item) noexcept {
    for (int index = 0; index < 3; ++index) {
        if (live.position[index] != item.position[index] ||
            live.angles[index] != item.angles[index])
            return false;
    }
    return live.scale == item.scale;
}

bool same_light(const LiveItem& live, const Item& item) noexcept {
    if (live.light_type != item.light_type)
        return false;
    for (int index = 0; index < 3; ++index)
        if (live.color[index] != item.color[index])
            return false;
    return live.intensity == item.intensity && live.radius == item.radius &&
           live.inner_cone == item.inner_cone && live.outer_cone == item.outer_cone;
}

bool same_model(const LiveItem& live, const Item& item) noexcept {
    return std::strncmp(live.model, item.model, kModelBytes) == 0;
}

void add_delete(Plan& plan, std::uint32_t uid) noexcept {
    if (plan.delete_count < kMaxItems)
        plan.deletes[plan.delete_count++] = uid;
}
void add_create(Plan& plan, std::uint32_t uid) noexcept {
    if (plan.create_count < kMaxItems)
        plan.creates[plan.create_count++] = uid;
}
void add_transform(Plan& plan, std::uint32_t uid) noexcept {
    if (plan.transform_count < kMaxItems)
        plan.transforms[plan.transform_count++] = uid;
}
void add_light(Plan& plan, std::uint32_t uid) noexcept {
    if (plan.light_count < kMaxItems)
        plan.lights[plan.light_count++] = uid;
}
void add_flags(Plan& plan, std::uint32_t uid) noexcept {
    if (plan.flags_count < kMaxItems)
        plan.flags[plan.flags_count++] = uid;
}

const LiveItem* find_live(const LiveItem* live, std::size_t count, std::uint32_t uid) noexcept {
    for (std::size_t index = 0; index < count; ++index)
        if (live[index].uid == uid)
            return &live[index];
    return nullptr;
}
} // namespace

bool valid_header(const SceneSandboxWireHeader& header) noexcept {
    return std::memcmp(header.magic, kMagic, sizeof(kMagic)) == 0 && header.abi == kAbi &&
           (header.sequence & 1u) == 0 && (header.flags & ~kHeaderFlagMask) == 0 &&
           header.count <= kMaxItems && header.capacity == kMaxItems &&
           header.reserved == 0 &&
           (header.selected == kAllSelected || header.selected < header.count) &&
           std::memchr(header.cache_dir, 0, sizeof(header.cache_dir)) != nullptr;
}

bool decode_row(const SceneSandboxWireRow& row, Item& out, const char** error) noexcept {
    if (error)
        *error = "";
    if (row.uid == 0) {
        if (error)
            *error = "row uid is zero";
        return false;
    }
    if (row.flags & ~kRowFlagMask) {
        if (error)
            *error = "row flags are unknown";
        return false;
    }
    if (row.library_index >= kLibraryCount) {
        if (error)
            *error = "row library index is unknown";
        return false;
    }
    if (row.light_type >= kWireLightTypeCount) {
        if (error)
            *error = "row light type is unknown";
        return false;
    }
    const bool light = derived_light(row);
    if (((row.flags & kRowLight) != 0) != light) {
        if (error)
            *error = "row light bit does not match its library entry";
        return false;
    }
    if (light && (row.flags & kRowRig)) {
        if (error)
            *error = "a light row cannot be a rig";
        return false;
    }
    if (!finite3(row.position) || !finite3(row.angles) || !finite3(row.color) ||
        !finite(row.scale) || !finite(row.intensity) || !finite(row.radius) ||
        !finite(row.inner_cone) || !finite(row.outer_cone)) {
        if (error)
            *error = "row contains a non-finite value";
        return false;
    }
    for (float value : row.position)
        if (std::abs(value) > kPositionLimit) {
            if (error)
                *error = "row position is outside the reviewed range";
            return false;
        }
    for (float value : row.angles)
        if (std::abs(value) > kAngleLimit) {
            if (error)
                *error = "row angles are outside the reviewed range";
            return false;
        }
    for (float value : row.color)
        if (value < 0.0f || value > 1.0f) {
            if (error)
                *error = "row color is outside 0..1";
            return false;
        }
    if (!in_range(row.scale, kScaleMin, kScaleMax) ||
        !in_range(row.intensity, kIntensityMin, kIntensityMax) ||
        !in_range(row.radius, kRadiusMin, kRadiusMax) ||
        !in_range(row.inner_cone, kInnerConeMin, kInnerConeMax) ||
        !in_range(row.outer_cone, kOuterConeMin, kOuterConeMax) ||
        row.outer_cone < row.inner_cone) {
        if (error)
            *error = "row light parameters are outside the reviewed range";
        return false;
    }
    if (!std::memchr(row.name, 0, sizeof(row.name))) {
        if (error)
            *error = "row name is not NUL-terminated";
        return false;
    }
    Item item{};
    item.uid = row.uid;
    item.flags = row.flags;
    item.library_index = row.library_index;
    item.light_type = row.light_type;
    for (int index = 0; index < 3; ++index) {
        item.position[index] = row.position[index];
        item.angles[index] = row.angles[index];
        item.color[index] = row.color[index];
    }
    item.scale = row.scale;
    item.intensity = row.intensity;
    item.radius = row.radius;
    item.inner_cone = row.inner_cone;
    item.outer_cone = row.outer_cone;
    item.is_light = light;
    std::memcpy(item.name, row.name, sizeof(item.name));
    if (!accept_model(row, item, error))
        return false;
    out = item;
    return true;
}

bool decode(const SceneSandboxWireBlock& block, Config& out) noexcept {
    Config decoded{};
    if (!valid_header(block.header))
        return false;
    decoded.sequence = block.header.sequence;
    decoded.flags = block.header.flags;
    decoded.selected = block.header.selected;
    decoded.active = (block.header.flags & kHeaderActive) != 0;
    decoded.prewarmed = (block.header.flags & kHeaderThumbs) != 0;
    std::memcpy(decoded.cache_dir.data(), block.header.cache_dir,
                sizeof(decoded.cache_dir));
    for (std::uint32_t index = 0; index < block.header.count; ++index) {
        Item item{};
        if (!decode_row(block.rows[index], item, nullptr)) {
            ++decoded.rejected;
            continue;
        }
        bool duplicate = false;
        for (std::uint32_t seen = 0; seen < decoded.count && !duplicate; ++seen)
            duplicate = decoded.items[seen].uid == item.uid;
        if (duplicate) {
            ++decoded.rejected;
            continue;
        }
        decoded.items[decoded.count++] = item;
    }
    out = decoded;
    return true;
}

bool decode(const void* bytes, std::size_t size, Config& out) noexcept {
    if (!bytes || size < kBlockBytes)
        return false;
    SceneSandboxWireBlock block{};
    std::memcpy(&block, bytes, sizeof(block));
    return decode(block, out);
}

bool normalize_vmdl_source_path(std::string_view path, std::string& out) noexcept {
    if (path.empty() || path.size() >= kModelBytes || path.front() == '/' ||
        path.front() == '\\' || path.find('\\') != std::string_view::npos ||
        path.find('\0') != std::string_view::npos ||
        path.find(':') != std::string_view::npos)
        return false;
    std::string_view source = path;
    if (ends_with_ascii_case(source, ".vmdl_c"))
        source = source.substr(0, source.size() - 2);
    else if (!ends_with_ascii_case(source, ".vmdl"))
        return false;
    if (!starts_with_ascii_case(source, "models/"))
        return false;
    std::size_t start = 0;
    for (;;) {
        const auto slash = source.find('/', start);
        const std::string_view component =
            source.substr(start, slash == std::string_view::npos ? std::string_view::npos
                                                                 : slash - start);
        if (component.empty() || component == "." || component == "..")
            return false;
        if (slash == std::string_view::npos)
            break;
        start = slash + 1;
    }
    try {
        out.assign(source.data(), source.size());
    } catch (...) {
        return false;
    }
    return true;
}

bool normalize_vmdl_source_path(std::string_view path, char (&out)[kModelBytes]) noexcept {
    std::string normalized;
    if (!normalize_vmdl_source_path(path, normalized) || normalized.size() >= kModelBytes)
        return false;
    std::memset(out, 0, sizeof(out));
    std::memcpy(out, normalized.data(), normalized.size());
    return true;
}

bool build_transform(const Item& item, Transform& out) noexcept {
    if (!finite3(item.position) || !finite3(item.angles) || !finite(item.scale) ||
        !in_range(item.scale, kScaleMin, kScaleMax))
        return false;
    for (float value : item.position)
        if (std::abs(value) > kPositionLimit)
            return false;
    for (float value : item.angles)
        if (std::abs(value) > kAngleLimit)
            return false;
    const auto axes = source_axes(item.angles[0], item.angles[1], item.angles[2]);
    float forward[3] = {float(axes.forward[0]), float(axes.forward[1]),
                        float(axes.forward[2])};
    float left[3] = {float(-axes.right[0]), float(-axes.right[1]), float(-axes.right[2])};
    float up[3] = {float(axes.up[0]), float(axes.up[1]), float(axes.up[2])};
    auto normalize3 = [](float* value) noexcept {
        const float length =
            std::sqrt(value[0] * value[0] + value[1] * value[1] + value[2] * value[2]);
        if (!(length > 1e-6f))
            return false;
        value[0] /= length;
        value[1] /= length;
        value[2] /= length;
        return true;
    };
    if (!normalize3(forward) || !normalize3(left) || !normalize3(up))
        return false;
    Transform result{};
    for (int index = 0; index < 3; ++index)
        result.position[index] = item.position[index];
    result.scale = item.scale;
    // Source matrix3x4_t: columns 0, 1, 2 are forward/left/up scaled by
    // uniform scale, and column 3 is world translation (RE_REPORT.md §12.3).
    for (int row = 0; row < 3; ++row) {
        result.matrix[row][0] = forward[row] * item.scale;
        result.matrix[row][1] = left[row] * item.scale;
        result.matrix[row][2] = up[row] * item.scale;
        result.forward[row] = forward[row];
    }
    result.matrix[0][3] = item.position[0];
    result.matrix[1][3] = item.position[1];
    result.matrix[2][3] = item.position[2];
    // Column-basis rotation matrix M = [forward | left | up] -> unit quaternion (x, y, z, w).
    const float m00 = forward[0], m10 = forward[1], m20 = forward[2];
    const float m01 = left[0],    m11 = left[1],    m21 = left[2];
    const float m02 = up[0],      m12 = up[1],      m22 = up[2];
    const float trace = m00 + m11 + m22;
    float quat[4]{};
    if (trace > 0.0f) {
        const float scale = std::sqrt(trace + 1.0f) * 2.0f;
        quat[3] = 0.25f * scale;
        quat[0] = (m21 - m12) / scale;
        quat[1] = (m02 - m20) / scale;
        quat[2] = (m10 - m01) / scale;
    } else if (m00 > m11 && m00 > m22) {
        const float scale = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        quat[3] = (m21 - m12) / scale;
        quat[0] = 0.25f * scale;
        quat[1] = (m01 + m10) / scale;
        quat[2] = (m02 + m20) / scale;
    } else if (m11 > m22) {
        const float scale = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        quat[3] = (m02 - m20) / scale;
        quat[0] = (m01 + m10) / scale;
        quat[1] = 0.25f * scale;
        quat[2] = (m12 + m21) / scale;
    } else {
        const float scale = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        quat[3] = (m10 - m01) / scale;
        quat[0] = (m02 + m20) / scale;
        quat[1] = (m12 + m21) / scale;
        quat[2] = 0.25f * scale;
    }
    const float length = std::sqrt(quat[0] * quat[0] + quat[1] * quat[1] +
                                   quat[2] * quat[2] + quat[3] * quat[3]);
    if (!(length > 1e-6f) || !finite(length))
        return false;
    for (float& value : quat)
        value /= length;
    if (quat[3] < 0.0f)
        for (float& value : quat)
            value = -value;
    for (int index = 0; index < 4; ++index)
        result.quat[index] = quat[index];
    out = result;
    return true;
}

bool write_matrix3x4(const Transform& transform, unsigned char* out) noexcept {
    if (!out)
        return false;
    std::memcpy(out, transform.matrix, sizeof(transform.matrix));
    return true;
}

std::uint8_t engine_light_type(std::uint32_t wire_type) noexcept {
    switch (wire_type) {
    case kWireOmni:
        return kEngineOmni;
    case kWireSpot:
        return kEngineSpot;
    case kWireDirectional:
        return kEngineDirectional;
    case kWireOrtho:
        return kEngineOrtho;
    case kWireBarn:
        return kEngineOrtho;
    default:
        return 0;
    }
}

LightAperture light_aperture(std::uint32_t wire_type, float radius, float inner_cone,
                             float outer_cone) noexcept {
    LightAperture aperture{};
    if (wire_type != kWireOrtho && wire_type != kWireBarn)
        return aperture;
    const auto side = [radius](float degrees) noexcept {
        const float angle = std::clamp(degrees, 1.0f, 89.5f) * kDegreesToRadians;
        const float length = (std::isfinite(radius) ? radius : 0.0f) * std::sin(angle);
        return std::clamp(length, kLightApertureMin, kLightApertureMax);
    };
    aperture.width = side(outer_cone);
    aperture.height = wire_type == kWireBarn ? side(std::max(inner_cone, 1.0f)) : aperture.width;
    const float longest = std::max(aperture.width, aperture.height);
    const auto scaled = [longest](float length) noexcept {
        const float value = float(kLightShadowResolution) * length / longest;
        return std::max(kLightShadowResolutionMin, std::int32_t(value + 0.5f));
    };
    aperture.shadow_width = scaled(aperture.width);
    aperture.shadow_height = scaled(aperture.height);
    return aperture;
}

bool build_light_desc(const Item& item, unsigned char* out) noexcept {
    if (!out || !item.is_light)
        return false;
    const auto type = engine_light_type(item.light_type);
    if (!type)
        return false;
    if (!finite3(item.position) || !finite3(item.angles) || !finite3(item.color) ||
        !finite(item.intensity) || !finite(item.radius) || !finite(item.inner_cone) ||
        !finite(item.outer_cone) || item.outer_cone < item.inner_cone)
        return false;
    Transform transform{};
    if (!build_transform(item, transform))
        return false;
    std::memset(out, 0, kLightDescBytes);
    store_u32(out, kDescType, type);
    // Source 2 local lights use inverse-square attenuation normalized at 100
    // Hammer units (client+0x22D69C0: scale = c0 + 100*c1 + 10000*c2).
    // Ortho/barn beams are parallel like the sun, so they use constant
    // attenuation; unlike the sun, +0xA4 stays the forward (beam) direction
    // (live 6889: a negated ortho direction lit nothing).
    const bool directional = type == kEngineDirectional;
    const bool parallel = directional || type == kEngineOrtho;
    const float atten_const = parallel ? 1.0f : 0.0f;
    const float atten_linear = 0.0f;
    const float atten_quad = parallel ? 0.0f : 1.0f;
    const float atten_scale = atten_const + 100.0f * atten_linear + 10000.0f * atten_quad;
    // A hidden light keeps its object but emits nothing: +0x78..+0x7A alone do
    // not silence an ortho beam (live 6889), so the color is zeroed too.
    const float emit = item.visible() ? item.intensity * atten_scale : 0.0f;
    const float red = item.color[0] * emit;
    const float green = item.color[1] * emit;
    const float blue = item.color[2] * emit;
    for (std::size_t offset : {kDescColorA, kDescColorB}) {
        store_f32(out, offset + 0, red);
        store_f32(out, offset + 4, green);
        store_f32(out, offset + 8, blue);
    }
    store_f32(out, kDescRange, item.radius);
    store_f32(out, kDescFalloff, 1.0f);
    store_f32(out, kDescAttenConst, atten_const);
    store_f32(out, kDescAttenLinear, atten_linear);
    store_f32(out, kDescAttenQuad, atten_quad);
    store_f32(out, kDescInnerCone, item.inner_cone);
    store_f32(out, kDescOuterCone, item.outer_cone);
    store_i32(out, kDescCookie, -1);
    // Match CLightObjectDesc::CLightObjectDesc() defaults (client+0xA1F150):
    // +0x3C..+0x3F = {0, castShadows, 1, 0xFF}, +0x68/+0x6C = {0.1f, 0.05f},
    // +0x70 = -1, +0x74 = 0xFF, +0x76 = 1, +0x78..+0x7A = diffuse/spec/trans.
    // Shadows (SHADOW_RE_NOTES.md): CLightBinner::AddLight requests a shadow
    // map when +0x3D == 1, sized max(+0x40, +0x44). +0x74 stays 0xFF (the
    // dynamic, non-baked channel) even when hidden: any other value routes the
    // light to a baked channel that allocates a shadow map regardless of +0x3D.
    // A hidden light also drops its shadow so it frees its atlas slot.
    const bool visible = item.visible();
    const bool shadows = visible && item.cast_shadows();
    store_u8(out, kDescShadowStyle, 0);
    store_u8(out, kDescCastShadows, shadows ? 1 : 0);
    store_u8(out, kDescDirectEnabled, 1);
    store_u8(out, kDescShadowPriority, 0xFFu);
    const LightAperture aperture =
        light_aperture(item.light_type, item.radius, item.inner_cone, item.outer_cone);
    store_i32(out, kLightDescShadowWidth, aperture.shadow_width);
    store_i32(out, kLightDescShadowHeight, aperture.shadow_height);
    store_f32(out, kLightDescOrthoWidth, aperture.width);
    store_f32(out, kLightDescOrthoHeight, aperture.height);
    store_f32(out, kDescShadowBiasA, 0.1f);
    store_f32(out, kDescShadowBiasB, 0.05f);
    store_i32(out, kDescBakeIndex, -1);
    store_u8(out, kDescLayerMask, kLightShadowChannelDynamic);
    store_u8(out, kDescWorldDirect, 1);
    store_u8(out, kDescRenderDiffuse, visible ? 1 : 0);
    store_u8(out, kDescRenderSpecular, visible ? 1 : 0);
    store_u8(out, kDescRenderTransmissive, visible ? 1 : 0);
    store_u8(out, kDescLightEnabled, 0);
    store_f32(out, kDescIntensityScale, 1.0f);
    store_f32(out, kDescBrightness, 1.0f);
    float direction[3] = {transform.forward[0], transform.forward[1], transform.forward[2]};
    if (directional) {
        direction[0] = -direction[0];
        direction[1] = -direction[1];
        direction[2] = -direction[2];
    }
    const float left_vec[3] = {transform.matrix[0][1] / item.scale,
                               transform.matrix[1][1] / item.scale,
                               transform.matrix[2][1] / item.scale};
    const float up_vec[3] = {transform.matrix[0][2] / item.scale,
                             transform.matrix[1][2] / item.scale,
                             transform.matrix[2][2] / item.scale};
    for (int index = 0; index < 3; ++index) {
        store_f32(out, kDescPosition + std::size_t(index) * 4, item.position[index]);
        store_f32(out, kDescDirection + std::size_t(index) * 4, direction[index]);
        store_f32(out, kDescUp + std::size_t(index) * 4, up_vec[index]);
        store_f32(out, kDescBoundsMins + std::size_t(index) * 4,
                  item.position[index] - item.radius);
        store_f32(out, kDescBoundsMaxs + std::size_t(index) * 4,
                  item.position[index] + item.radius);
    }
    const float axes[3][3] = {{transform.forward[0], transform.forward[1],
                               transform.forward[2]},
                              {left_vec[0], left_vec[1], left_vec[2]},
                              {up_vec[0], up_vec[1], up_vec[2]}};
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column)
            store_f32(out, kDescBasis + std::size_t(row) * 16 + std::size_t(column) * 4,
                      axes[row][column]);
        store_f32(out, kDescBasis + std::size_t(row) * 16 + 12, 0.0f);
    }
    store_u32(out, kDescFlags, 0x8u);
    return true;
}

void normalize_light_desc(unsigned char* desc) noexcept {
    if (!desc)
        return;
    const std::int32_t type = load_i32(desc, kDescType);
    const float atten_const = load_f32(desc, kDescAttenConst);
    const float atten_linear = load_f32(desc, kDescAttenLinear);
    const float atten_quad = load_f32(desc, kDescAttenQuad);
    std::uint32_t flags = (load_u32(desc, kDescFlags) & ~0x7u) | 0x8u;
    if (atten_const != 0.0f)
        flags |= 1u;
    if (atten_linear != 0.0f)
        flags |= 2u;
    if (atten_quad != 0.0f)
        flags |= 4u;
    if (desc[kDescShadowStyle] == 1)
        flags |= 0x20u;
    store_u32(desc, kDescFlags, flags);

    if (type == std::int32_t(kEngineSpot) || desc[kDescLightEnabled] == 1) {
        const float inner = load_f32(desc, kDescInnerCone);
        const float outer = load_f32(desc, kDescOuterCone);
        const float inner_cosine = std::cos(inner * kDegreesToRadians);
        const float outer_cosine = std::cos(outer * kDegreesToRadians);
        const float clamped_cosine = std::cos(std::min(outer, 89.9f) * kDegreesToRadians);
        store_f32(desc, kDescInnerCosine, inner_cosine);
        store_f32(desc, kDescOuterCosine, outer_cosine);
        store_f32(desc, kDescClampedCosine, clamped_cosine);
        const float difference = inner_cosine - outer_cosine;
        store_f32(desc, kDescCosineScale, difference > 1e-6f ? 1.0f / difference : 1.0f);
    } else {
        store_f32(desc, kDescInnerCosine, 1.0f);
        store_f32(desc, kDescOuterCosine, 1.0f);
        store_f32(desc, kDescClampedCosine, 1.0f);
        store_f32(desc, kDescCosineScale, 1.0f);
    }

    const float range = load_f32(desc, kDescRange);
    float range_atten = 0.0f;
    if (atten_const <= 0.0f && range > 0.0f) {
        const float denom = 1.0f + range * atten_linear + range * range * atten_quad;
        if (denom > 0.0f)
            range_atten = 1.0f / denom;
    }
    store_f32(desc, kDescRangeAtten, range_atten);

    if (type == std::int32_t(kEngineDirectional)) {
        for (int index = 0; index < 3; ++index) {
            const float dir = load_f32(desc, kDescDirection + std::size_t(index) * 4);
            store_f32(desc, kDescPosition + std::size_t(index) * 4, dir * 1.0e5f);
            store_f32(desc, kDescBoundsMins + std::size_t(index) * 4, -1.0e6f);
            store_f32(desc, kDescBoundsMaxs + std::size_t(index) * 4, 1.0e6f);
        }
    } else {
        for (int index = 0; index < 3; ++index) {
            const float pos = load_f32(desc, kDescPosition + std::size_t(index) * 4);
            store_f32(desc, kDescBoundsMins + std::size_t(index) * 4, pos - range);
            store_f32(desc, kDescBoundsMaxs + std::size_t(index) * 4, pos + range);
        }
    }
}

bool spawnable(const Item& item) noexcept {
    return item.is_light || item.has_model();
}

bool apply_drag_override(Config& config, std::uint32_t uid, const float position[3],
                         const float angles[3], float scale) noexcept {
    if (!uid || !position || !angles)
        return false;
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(position[axis]) || !std::isfinite(angles[axis]))
            return false;
    if (!std::isfinite(scale) || scale <= 0.0f)
        return false;
    for (std::uint32_t index = 0; index < std::min<std::uint32_t>(config.count, kMaxItems);
         ++index) {
        Item& item = config.items[index];
        if (item.uid != uid)
            continue;
        for (int axis = 0; axis < 3; ++axis) {
            item.position[axis] = std::clamp(position[axis], -kPositionLimit, kPositionLimit);
            item.angles[axis] = std::clamp(angles[axis], -kAngleLimit, kAngleLimit);
        }
        item.scale = std::clamp(scale, kScaleMin, kScaleMax);
        return true;
    }
    return false;
}

std::uint32_t owner_handle(const Item& item, std::uint32_t player_handle) noexcept {
    if (!item.include_in_players() || player_handle == kNoOwner)
        return kNoOwner;
    return player_handle;
}

Plan reconcile(const Config& desired, const LiveItem* live, std::size_t live_count,
               std::uint32_t live_world_generation,
               std::uint32_t world_generation) noexcept {
    Plan plan{};
    plan.rejected = desired.rejected;
    live_count = std::min(live_count, kMaxItems);
    if (live_world_generation != world_generation) {
        // The world that owned every handle is gone. Recreate from scratch; the
        // runtime drops the old handles without calling the destroyed world.
        plan.world_reset = true;
        for (std::size_t index = 0; index < live_count; ++index)
            add_delete(plan, live[index].uid);
        for (std::uint32_t index = 0; index < desired.count; ++index)
            if (spawnable(desired.items[index]))
                add_create(plan, desired.items[index].uid);
        return plan;
    }
    for (std::size_t index = 0; index < live_count; ++index) {
        const LiveItem& current = live[index];
        const Item* item = desired.find(current.uid);
        if (!item || !spawnable(*item)) {
            add_delete(plan, current.uid);
            continue;
        }
        if (current.is_light != item->is_light || !same_model(current, *item) ||
            (item->is_light && current.light_type != item->light_type) ||
            ((current.flags ^ item->flags) & kRowRig) != 0) {
            // A different kind, model, light class or object desc (static vs
            // animatable) is a different engine object.
            add_delete(plan, current.uid);
            add_create(plan, current.uid);
            continue;
        }
        if (current.state != LiveState::Spawned)
            continue;  // pending or failed: leave it to the loader/creator
        if (item->is_light) {
            if (!same_transform(current, *item) || !same_light(current, *item) ||
                ((current.flags ^ item->flags) & (kRowShadows | kRowVisible)) != 0)
                add_light(plan, current.uid);
        } else if (!same_transform(current, *item)) {
            add_transform(plan, current.uid);
        }
        if (current.flags != item->flags)
            add_flags(plan, current.uid);
    }
    for (std::uint32_t index = 0; index < desired.count; ++index) {
        const Item& item = desired.items[index];
        if (spawnable(item) && !find_live(live, live_count, item.uid))
            add_create(plan, item.uid);
    }
    return plan;
}

} // namespace dolly::scene_sandbox
