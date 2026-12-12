#include "dolly_scene_sandbox.hpp"
#include "dolly_source_axes.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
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

bool derived_plume(const SceneSandboxWireRow& row) noexcept {
    return row.library_index == kPlumeIndex;
}

bool derived_fog_volume(const SceneSandboxWireRow& row) noexcept {
    return row.library_index == kFogVolumeIndex;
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
    if (derived_light(row) || derived_plume(row) || derived_fog_volume(row))
        return true; // a light, plume or fog volume cannot name a model; ignore the text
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
           live.inner_cone == item.inner_cone && live.outer_cone == item.outer_cone &&
           live.softness == item.softness && live.soft_y == item.soft_y &&
           live.luminaire_scale == item.luminaire_scale;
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
    const bool fog_vol = derived_fog_volume(row);
    const std::uint32_t allowed_flags =
        kRowFlagMask | kRowRetiredLightMode | (fog_vol ? kRowFogHeightMask : 0u);
    // Retired light-mode bits (5..6) are tolerated and dropped below.
    if (row.flags & ~allowed_flags) {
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
    const bool plume = derived_plume(row);
    if (((row.flags & kRowPlume) != 0) != plume) {
        if (error)
            *error = "row plume bit does not match its library entry";
        return false;
    }
    if (plume && (row.flags & kRowRig)) {
        if (error)
            *error = "a plume row cannot be a rig";
        return false;
    }
    if (((row.flags & kRowFogVolume) != 0) != fog_vol) {
        if (error)
            *error = "row fog volume bit does not match its library entry";
        return false;
    }
    if (fog_vol && (row.flags & kRowRig)) {
        if (error)
            *error = "a fog volume row cannot be a rig";
        return false;
    }
    if (!light && (row.flags & (kRowVolumetricFog | kRowAttachCamera | kRowNaturalFalloff))) {
        if (error)
            *error = "only a light row supports fog, camera-mount, or falloff flags";
        return false;
    }
    if (!finite3(row.position) || !finite3(row.angles) || !finite3(row.color) ||
        !finite(row.scale) || !finite(row.intensity) || !finite(row.radius) ||
        !finite(row.inner_cone) || !finite(row.outer_cone) || !finite(row.softness)) {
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
        !in_range(row.intensity, kIntensityMin, fog_vol ? fog::kDensityMax : kIntensityMax) ||
        !in_range(row.radius, kRadiusMin, kRadiusMax) ||
        !in_range(row.softness, kSoftnessMin, kSoftnessMax)) {
        if (error)
            *error = "row light parameters are outside the reviewed range";
        return false;
    }
    if (fog_vol) {
        if (!in_range(row.inner_cone, fog::kAspectMin, fog::kAspectMax) ||
            !in_range(row.outer_cone, fog::kAspectMin, fog::kAspectMax)) {
            if (error)
                *error = "fog volume aspect ratios are outside the reviewed range";
            return false;
        }
    } else if (!in_range(row.inner_cone, kInnerConeMin, kInnerConeMax) ||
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
    item.flags = row.flags & kRowFlagMask;
    item.fog_height_falloff =
        fog_vol ? static_cast<float>((row.flags & kRowFogHeightMask) >> kRowFogHeightShift) / 255.0f
                : 0.0f;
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
    item.softness = light || plume ? row.softness : 0.0f;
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

bool apply_light_ext(const LightExtBlock& block, Config& config) noexcept {
    const LightExtHeader& header = block.header;
    if (std::memcmp(header.magic, kLightExtMagic, sizeof(kLightExtMagic)) != 0 ||
        header.abi != kLightExtAbi || (header.sequence & 1u) != 0 || header.count > kMaxItems)
        return false;
    for (std::uint32_t index = 0; index < header.count; ++index) {
        const LightExtRow& row = block.rows[index];
        const bool linked = row.soft_y == kSoftYLinked;
        if (!row.uid || row.reserved != 0.0f ||
            !(linked || in_range(row.soft_y, kSoftnessMin, kSoftnessMax)) ||
            !in_range(row.luminaire_scale, kLuminaireScaleMin, kLuminaireScaleMax))
            continue;
        for (std::uint32_t at = 0; at < std::min<std::uint32_t>(config.count, kMaxItems); ++at) {
            Item& item = config.items[at];
            if (item.uid != row.uid || !item.is_light)
                continue;
            item.soft_y = row.soft_y;
            item.luminaire_scale = row.luminaire_scale;
            break;
        }
    }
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
        // An engine directional light (type 2) made through CreateLightObject
        // only reaches the particle light list: live, the world, props and
        // heroes stayed unlit (SHADOW_RE_NOTES 4.2). Directional is a broad
        // ortho beam instead (light_aperture, kDirectionalReach), the parallel
        // path that lights the world.
        return kEngineOrtho;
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
    if (wire_type == kWireDirectional) {
        // The sun-like beam: the widest square aperture, one full-size
        // shadow map; the cones and radius do not narrow it.
        aperture.width = aperture.height = kLightApertureMax;
        aperture.shadow_width = aperture.shadow_height = kLightShadowResolution;
        return aperture;
    }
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
    const float red = srgb_to_linear(item.color[0]) * emit;
    const float green = srgb_to_linear(item.color[1]) * emit;
    const float blue = srgb_to_linear(item.color[2]) * emit;
    for (std::size_t offset : {kDescColorA, kDescColorB}) {
        store_f32(out, offset + 0, red);
        store_f32(out, offset + 4, green);
        store_f32(out, offset + 8, blue);
    }
    // Directional reaches as far as the longest light (its ortho beam's length).
    const float reach = item.light_type == kWireDirectional ? kDirectionalReach : item.radius;
    store_f32(out, kDescRange, reach);
    // Softness widens the parallel (directional / ortho) beam falloff; local
    // lights soften through their barn-light path instead. Natural falloff
    // uses a steeper physical exponent when falling back to CLightObjectDesc.
    store_f32(out, kDescFalloff,
              parallel ? directional_falloff(item.softness)
                       : (item.natural_falloff() ? 2.0f : 1.0f));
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
        store_f32(out, kDescBoundsMins + std::size_t(index) * 4, item.position[index] - reach);
        store_f32(out, kDescBoundsMaxs + std::size_t(index) * 4, item.position[index] + reach);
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

namespace {
// CBarnLightObjectDesc_t fields written by light_omni2 (client 0x22E1150).
constexpr std::size_t kBarnDescProjection = 0x00;  // float[4][4], light-local -> clip
constexpr std::size_t kBarnDescInverse = 0x40;     // float[4][4]
constexpr std::size_t kBarnDescNearPlane = 0x80;   // normal + distance
constexpr std::size_t kBarnDescLuminaireScale = 0x9C;
constexpr std::size_t kBarnDescSoftX = 0xA0;
constexpr std::size_t kBarnDescSoftY = 0xA4;
constexpr std::size_t kBarnDescRangeFade = 0xC8;  // r / (r - fade), 1 / (fade - r)
constexpr std::size_t kBarnDescConstant = 0xD0;   // (0, 0, 0, 1)
constexpr std::size_t kBarnDescCone = 0xE0;       // cos(o)/(cos(o)-cos(i)), 1/(...), size y
constexpr std::uint32_t kBarnSoftHard = 0x3F7FFFFEu;  // clamp(1 - soft, 0, 0.9999999)
constexpr std::uint8_t kBarnFlagLit = 2;
constexpr std::uint8_t kBarnFlagBox = 1;
constexpr float kHalfPi = 1.57079637f;
constexpr float kQuarterPi = 0.785398185f;
constexpr float kThreeQuarterPi = 2.35619450f;
constexpr float kPi = 3.14159274f;

using Mat4 = std::array<std::array<float, 4>, 4>;

Mat4 identity4() noexcept {
    Mat4 m{};
    for (int i = 0; i < 4; ++i)
        m[i][i] = 1.0f;
    return m;
}

Mat4 multiply(const Mat4& a, const Mat4& b) noexcept {
    Mat4 out{};
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
                sum += a[row][k] * b[k][column];
            out[row][column] = sum;
        }
    return out;
}

// Gauss-Jordan with partial pivoting in double, like the reference port.
bool invert(const Mat4& m, Mat4& out) noexcept {
    double a[4][8]{};
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column)
            a[row][column] = m[row][column];
        a[row][4 + row] = 1.0;
    }
    for (int column = 0; column < 4; ++column) {
        int pivot = column;
        for (int row = column + 1; row < 4; ++row)
            if (std::abs(a[row][column]) > std::abs(a[pivot][column]))
                pivot = row;
        if (!(std::abs(a[pivot][column]) > 1e-30))
            return false;
        if (pivot != column)
            for (int k = 0; k < 8; ++k)
                std::swap(a[pivot][k], a[column][k]);
        const double scale = 1.0 / a[column][column];
        for (int k = 0; k < 8; ++k)
            a[column][k] *= scale;
        for (int row = 0; row < 4; ++row) {
            if (row == column)
                continue;
            const double factor = a[row][column];
            if (factor != 0.0)
                for (int k = 0; k < 8; ++k)
                    a[row][k] -= factor * a[column][k];
        }
    }
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column) {
            out[row][column] = float(a[row][4 + column]);
            if (!std::isfinite(out[row][column]))
                return false;
        }
    return true;
}

// Plane through the unprojected clip-space points (-1,-1,0), (1,-1,0) and
// (-1,1,0) (client 0x22E0190): unit normal and its dot with the first point.
bool near_plane(const Mat4& inverse, float out[4]) noexcept {
    double points[3][3]{};
    const double clip[3][2] = {{-1, -1}, {1, -1}, {-1, 1}};
    for (int p = 0; p < 3; ++p) {
        double v[4]{};
        for (int row = 0; row < 4; ++row)
            v[row] = inverse[row][0] * clip[p][0] + inverse[row][1] * clip[p][1] +
                     inverse[row][3];
        if (!(std::abs(v[3]) > 1e-30))
            return false;
        for (int axis = 0; axis < 3; ++axis)
            points[p][axis] = v[axis] / v[3];
    }
    double u[3], w[3];
    for (int axis = 0; axis < 3; ++axis) {
        u[axis] = points[2][axis] - points[0][axis];
        w[axis] = points[1][axis] - points[0][axis];
    }
    double n[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2],
                   u[0] * w[1] - u[1] * w[0]};
    const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(length > 1e-30))
        return false;
    for (double& value : n)
        value /= length;
    out[0] = float(n[0]);
    out[1] = float(n[1]);
    out[2] = float(n[2]);
    out[3] = float(n[0] * points[0][0] + n[1] * points[0][1] + n[2] * points[0][2]);
    return true;
}

struct BarnHeader {
    float color[3]{};
    float fade[2]{};
    float cone[3]{};
    std::uint8_t flags = kBarnFlagLit;
    // Barn-door edge feather at +0xA0 (X) / +0xA4 (Y): false keeps that
    // side's hard edge bits.
    bool feather = false;
    float soft = 0.0f;
    bool feather_y = false;
    float soft_y = 0.0f;
    float luminaire_scale = 1.0f;
};

// Fill one desc from its projection: inverse, near plane and the shared fields
// the generator writes before splitting into frusta (client 0x22E1303..0x22E147F).
bool write_barn_desc(const Mat4& projection, const BarnHeader& header,
                     unsigned char* out) noexcept {
    Mat4 inverse{};
    float plane[4]{};
    if (!invert(projection, inverse) || !near_plane(inverse, plane))
        return false;
    std::memset(out, 0, kBarnDescBytes);
    std::memcpy(out + kBarnDescProjection, projection.data(), 64);
    std::memcpy(out + kBarnDescInverse, inverse.data(), 64);
    std::memcpy(out + kBarnDescNearPlane, plane, sizeof(plane));
    store_f32(out, kBarnDescLuminaireScale, header.luminaire_scale);
    if (header.feather)
        store_f32(out, kBarnDescSoftX, header.soft);
    else
        store_u32(out, kBarnDescSoftX, kBarnSoftHard);
    if (header.feather_y)
        store_f32(out, kBarnDescSoftY, header.soft_y);
    else
        store_u32(out, kBarnDescSoftY, kBarnSoftHard);
    for (int axis = 0; axis < 3; ++axis) {
        store_f32(out, kBarnDescColor + std::size_t(axis) * 4, header.color[axis]);
        store_f32(out, kBarnDescCone + std::size_t(axis) * 4, header.cone[axis]);
    }
    store_i32(out, kBarnDescCookie, -1);
    store_f32(out, kBarnDescRangeFade, header.fade[0]);
    store_f32(out, kBarnDescRangeFade + 4, header.fade[1]);
    store_f32(out, kBarnDescConstant + 12, 1.0f);
    out[kBarnDescFlags] = header.flags;
    return true;
}

// Range window: full light to (1 - skirt) * range, then a linear fade to range.
void range_fade(float range, float skirt, float out[2]) noexcept {
    const float start = (1.0f - skirt) * range;
    const float end = std::max(range, std::nextafter(start, std::numeric_limits<float>::max()));
    out[0] = end / (end - start);
    out[1] = 1.0f / (start - end);
}

// Perspective frustum for one view basis: x' = r0.p - near, y' = r1.p,
// z' = r2.p; D3D depth with the given far plane (client 0x22E1C40 for near 1).
Mat4 face_projection(const float r0[3], const float r1[3], const float r2[3],
                     float far_plane) noexcept {
    Mat4 view = identity4();
    for (int axis = 0; axis < 3; ++axis) {
        view[0][axis] = r0[axis];
        view[1][axis] = r1[axis];
        view[2][axis] = r2[axis];
    }
    view[0][3] = -kBarnNear;
    const float span = far_plane - kBarnNear;
    const float depth = 1.0f / kBarnNear + (span > 0.0f ? 1.0f / span : 0.0f);
    Mat4 projection{};
    projection[0][1] = -1.0f;
    projection[1][2] = 1.0f;
    projection[2][0] = depth;
    projection[3][0] = 1.0f;
    projection[3][3] = kBarnNear;
    return multiply(projection, view);
}

bool finite_color(const float color[3]) noexcept {
    return color && std::isfinite(color[0]) && std::isfinite(color[1]) &&
           std::isfinite(color[2]);
}
} // namespace

bool uses_barn_light(std::uint32_t wire_type) noexcept {
    return wire_type == kWireOmni || wire_type == kWireSpot || wire_type == kWireBarn;
}

std::uint32_t generate_omni2_descs(const float color[3], bool cast_shadows, float range,
                                   float outer, float inner, float skirt,
                                   unsigned char (*out)[kBarnDescBytes], float size_y,
                                   float luminaire_scale) noexcept {
    if (!out || !finite_color(color) || !std::isfinite(range) || !(range > kBarnNear) ||
        !std::isfinite(outer) || !std::isfinite(inner) || !std::isfinite(skirt) ||
        skirt < 0.0f || skirt >= 1.0f || !std::isfinite(size_y) || size_y < 0.0f ||
        size_y >= range)
        return 0;
    const float clamped_outer = std::min(std::max(outer, 1.0f), 180.0f);
    const float outer_radians = clamped_outer * kDegreesToRadians;
    const float sin_outer = std::max(std::sin(outer_radians), 0.0f);
    const float cos_outer = std::cos(outer_radians);
    float angle = outer_radians;
    float reach = range;
    if (kHalfPi > angle)
        reach = std::max(range - size_y, 0.0f) * sin_outer + size_y;
    if (angle > kHalfPi)
        angle = std::atan2(sin_outer * 0.707106769f, cos_outer);
    float back = 0.0f;
    if (angle > kHalfPi)
        back = std::cos(kPi - angle) * range;
    // A luminaire with a radius never uses the single tight front frustum:
    // the cone widens to at least a hemisphere so the soft edge is not
    // clipped by the face walls (client 0x22DEA2D..0x22DEA3B).
    if (size_y > 0.0f)
        angle = std::max(kHalfPi, angle);
    std::uint32_t count = 1;
    if (cast_shadows) {
        count = 6;
        if (kThreeQuarterPi >= angle)
            count = 5;
        if (kQuarterPi >= angle)
            count = 1;
    }
    BarnHeader header{};
    for (int axis = 0; axis < 3; ++axis)
        header.color[axis] = color[axis];
    header.luminaire_scale = clamp_luminaire_scale(luminaire_scale);
    range_fade(range, skirt, header.fade);
    if (inner >= 180.0f) {
        header.cone[0] = 1.0f;
        header.cone[1] = 0.0f;
    } else {
        const float cos_inner = 0.0f >= inner ? 1.0f : std::cos(inner * kDegreesToRadians);
        float cos_edge = clamped_outer >= 180.0f ? -1.0f : cos_outer;
        cos_edge = std::min(cos_edge, std::nextafter(cos_inner, -std::numeric_limits<float>::max()));
        const float difference = cos_edge - cos_inner;
        header.cone[0] = cos_edge / difference;
        header.cone[1] = 1.0f / difference;
    }
    header.cone[2] = size_y;
    // Side-face scale for a cone wider than one face (client 0x22E147F).
    float side = std::numeric_limits<float>::infinity();
    float front = 1.0f;
    if (angle >= kThreeQuarterPi)
        side = 1.0f;
    else if (angle > kHalfPi)
        side = 1.0f / (std::tan(angle - kHalfPi) * 0.5f + 0.5f);
    else if (angle > kQuarterPi)
        side = 1.0f / (0.5f - std::tan(kHalfPi - angle) * 0.5f);
    else
        front = 1.0f / std::tan(angle);

    if (!cast_shadows) {
        // One box around the lit volume (client 0x22E1523).
        header.flags = kBarnFlagLit | kBarnFlagBox;
        Mat4 box{};
        const float inverse_reach = 1.0f / reach;
        const float inverse_depth = 1.0f / (back + range);
        box[0][2] = inverse_reach;
        box[1][1] = inverse_reach;
        box[2][0] = inverse_depth;
        box[2][3] = inverse_depth * back;
        box[3][3] = 1.0f;
        return write_barn_desc(box, header, out[0]) ? 1u : 0u;
    }
    struct Face {
        float r0[3], r1[3], r2[3];
    };
    static constexpr Face kFaces[6] = {
        {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},  {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}},
        {{0, 0, 1}, {0, 1, 0}, {-1, 0, 0}}, {{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}},
        {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}, {{-1, 0, 0}, {0, -1, 0}, {0, 0, 1}},
    };
    for (std::uint32_t face = 0; face < count; ++face) {
        const float far_plane =
            face == 0 ? range : face == 5 ? back : std::max(reach, kBarnNear + 1.0f);
        Mat4 scale = identity4();
        if (face == 0) {
            scale[0][0] = front;
            scale[1][1] = front;
        } else if (face == 1 || face == 2) {
            scale[1][1] = side;
            scale[1][3] = face == 1 ? 1.0f - side : side - 1.0f;
        } else if (face == 3 || face == 4) {
            scale[0][0] = side;
            scale[0][3] = face == 3 ? 1.0f - side : side - 1.0f;
        }
        const Mat4 projection = multiply(
            scale, face_projection(kFaces[face].r0, kFaces[face].r1, kFaces[face].r2, far_plane));
        if (!write_barn_desc(projection, header, out[face]))
            return 0;
    }
    return count;
}

bool generate_barn_projector_desc(const float color[3], float range, float half_width,
                                  float half_height, float skirt, unsigned char* out,
                                  float softness, float soft_y, float luminaire_scale) noexcept {
    if (!out || !finite_color(color) || !std::isfinite(range) || !(range > kBarnNear) ||
        !std::isfinite(half_width) || !std::isfinite(half_height) || !std::isfinite(skirt) ||
        skirt < 0.0f || skirt >= 1.0f || !std::isfinite(softness) || softness < 0.0f ||
        softness > 1.0f || !std::isfinite(soft_y) ||
        (soft_y != kSoftYLinked && (soft_y < 0.0f || soft_y > 1.0f)))
        return false;
    // A linked vertical side follows the horizontal one exactly (the legacy
    // desc); an independent one feathers on its own.
    const float vertical = soft_y == kSoftYLinked ? softness : soft_y;
    BarnHeader header{};
    for (int axis = 0; axis < 3; ++axis)
        header.color[axis] = color[axis];
    header.luminaire_scale = clamp_luminaire_scale(luminaire_scale);
    if (softness > 0.0f) {
        header.feather = true;
        header.soft = barn_edge_softness(softness);
    }
    if (vertical > 0.0f) {
        header.feather_y = true;
        header.soft_y = barn_edge_softness(vertical);
    }
    range_fade(range, skirt, header.fade);
    header.cone[0] = 1.0f;  // flat: the frustum edges are the aperture
    const auto cotangent = [](float degrees) noexcept {
        return 1.0f / std::tan(std::clamp(degrees, 1.0f, 89.5f) * kDegreesToRadians);
    };
    Mat4 scale = identity4();
    scale[0][0] = cotangent(half_width);
    scale[1][1] = cotangent(half_height);
    static constexpr float r0[3] = {1, 0, 0}, r1[3] = {0, 1, 0}, r2[3] = {0, 0, 1};
    return write_barn_desc(multiply(scale, face_projection(r0, r1, r2, range)), header, out);
}

bool build_barn_light(const Item& item, BarnLight& out) noexcept {
    if (!item.is_light || !uses_barn_light(item.light_type))
        return false;
    if (!finite3(item.position) || !finite3(item.angles) || !finite3(item.color) ||
        !finite(item.intensity) || !finite(item.radius) || !finite(item.inner_cone) ||
        !finite(item.outer_cone))
        return false;
    Item unit = item;
    unit.scale = 1.0f;
    Transform transform{};
    if (!build_transform(unit, transform))
        return false;
    BarnLight result{};
    std::memcpy(result.matrix, transform.matrix, sizeof(result.matrix));
    const bool visible = item.visible();
    result.cast_shadows = visible && item.cast_shadows();
    result.volumetric_fog = item.volumetric_fog();
    const float emit = visible ? std::max(item.intensity, 0.0f) * kBarnIntensityScale : 0.0f;
    const float color[3] = {srgb_to_linear(item.color[0]) * emit,
                            srgb_to_linear(item.color[1]) * emit,
                            srgb_to_linear(item.color[2]) * emit};
    const float range = std::clamp(item.radius, kRadiusMin, kRadiusMax);
    const float outer = std::clamp(item.outer_cone, kOuterConeMin, kOuterConeMax);
    const float inner = std::clamp(item.inner_cone, kInnerConeMin, outer);
    // Softness 0 is exactly the legacy hard light (skirt 0.1, no luminaire,
    // hard barn doors, the authored inner cone).
    const float softness = clamp_softness(item.softness);
    const float skirt = item.natural_falloff() ? std::max(0.95f, barn_skirt(softness))
                                               : barn_skirt(softness);
    const float size_y = luminaire_size(softness, range);
    const float luminaire = clamp_luminaire_scale(item.luminaire_scale);
    const float soft_y = item.soft_y == kSoftYLinked ? kSoftYLinked : clamp_softness(item.soft_y);
    unsigned char (*descs)[kBarnDescBytes] =
        reinterpret_cast<unsigned char (*)[kBarnDescBytes]>(result.descs.data());
    switch (item.light_type) {
    case kWireOmni:
        result.count = generate_omni2_descs(color, item.cast_shadows(), range, 180.0f, 180.0f,
                                            skirt, descs, size_y, luminaire);
        break;
    case kWireSpot:
        result.count =
            generate_omni2_descs(color, item.cast_shadows(), range, outer,
                                 spot_soft_inner(inner, softness), skirt, descs, size_y, luminaire);
        break;
    case kWireBarn:
        result.count = generate_barn_projector_desc(color, range, outer, std::max(inner, 1.0f),
                                                    skirt, descs[0], softness, soft_y, luminaire)
                           ? 1u
                           : 0u;
        break;
    default:
        return false;
    }
    if (!result.count)
        return false;
    out = result;
    return true;
}

std::uint32_t light_shadow_maps(const Item& item) noexcept {
    if (!item.is_light || !item.visible() || !item.cast_shadows())
        return 0;
    if (uses_barn_light(item.light_type)) {
        BarnLight light{};
        return build_barn_light(item, light) && light.cast_shadows ? light.count : 0u;
    }
    alignas(16) unsigned char desc[kLightDescBytes]{};
    if (!build_light_desc(item, desc))
        return 0;
    return desc[kDescCastShadows] ? 1u : 0u;
}

ShadowBudget scene_shadow_budget(const Item* items, std::size_t count) noexcept {
    ShadowBudget budget;
    if (!items)
        return budget;
    for (std::size_t i = 0; i < count; ++i) {
        const Item& item = items[i];
        if (!item.is_light)
            continue;
        ++budget.lights;
        const std::uint32_t maps = light_shadow_maps(item);
        if (!maps)
            continue;
        ++budget.shadowed;
        budget.total += maps;
        switch (item.light_type) {
        case kWireSpot: budget.spot += maps; break;
        case kWireBarn: budget.barn += maps; break;
        case kWireOmni: budget.omni += maps; break;
        default: budget.directional += maps; break;
        }
    }
    return budget;
}

std::uint32_t scene_shadow_maps(const Item* items, std::size_t count) noexcept {
    return scene_shadow_budget(items, count).total;
}

namespace {
constexpr double kQuatPi = 3.14159265358979323846;
bool finite_quat(const Quat& q) noexcept {
    return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z);
}
}  // namespace

Quat quat_normalized(const Quat& q) noexcept {
    const double length = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    if (!std::isfinite(length) || length < 1e-12)
        return Quat{};
    return Quat{q.w / length, q.x / length, q.y / length, q.z / length};
}

Quat quat_multiply(const Quat& a, const Quat& b) noexcept {
    return Quat{a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
                a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}

Quat quat_axis_angle(const std::array<double, 3>& axis, double degrees) noexcept {
    const double length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (!std::isfinite(length) || length < 1e-12 || !std::isfinite(degrees))
        return Quat{};
    const double half = degrees * kQuatPi / 360.0;
    const double s = std::sin(half) / length;
    return Quat{std::cos(half), axis[0] * s, axis[1] * s, axis[2] * s};
}

Quat quat_from_angles(const double angles[3]) noexcept {
    if (!angles || !std::isfinite(angles[0]) || !std::isfinite(angles[1]) ||
        !std::isfinite(angles[2]))
        return Quat{};
    // The rotation matrix's columns are the object's forward, left and up.
    const SourceAxes axes = source_axes(angles[0], angles[1], angles[2]);
    const double m00 = axes.forward[0], m10 = axes.forward[1], m20 = axes.forward[2];
    const double m01 = -axes.right[0], m11 = -axes.right[1], m21 = -axes.right[2];
    const double m02 = axes.up[0], m12 = axes.up[1], m22 = axes.up[2];
    Quat q;
    const double trace = m00 + m11 + m22;
    if (trace > 0) {
        const double s = std::sqrt(trace + 1.0) * 2;
        q = Quat{.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s};
    } else if (m00 > m11 && m00 > m22) {
        const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2;
        q = Quat{(m21 - m12) / s, .25 * s, (m01 + m10) / s, (m02 + m20) / s};
    } else if (m11 > m22) {
        const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2;
        q = Quat{(m02 - m20) / s, (m01 + m10) / s, .25 * s, (m12 + m21) / s};
    } else {
        const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2;
        q = Quat{(m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, .25 * s};
    }
    return quat_normalized(q);
}

bool angles_from_quat(const Quat& raw, double out[3]) noexcept {
    if (!out || !finite_quat(raw))
        return false;
    const double length = std::sqrt(raw.w * raw.w + raw.x * raw.x + raw.y * raw.y + raw.z * raw.z);
    if (!std::isfinite(length) || length < 1e-12)
        return false;
    const Quat q = quat_normalized(raw);
    const double w = q.w, x = q.x, y = q.y, z = q.z;
    // Columns of the rotation matrix: forward, left, up.
    const std::array<double, 3> forward{1 - 2 * (y * y + z * z), 2 * (x * y + w * z),
                                        2 * (x * z - w * y)};
    const std::array<double, 3> left{2 * (x * y - w * z), 1 - 2 * (x * x + z * z),
                                     2 * (y * z + w * x)};
    const std::array<double, 3> up{2 * (x * z + w * y), 2 * (y * z - w * x),
                                   1 - 2 * (x * x + y * y)};
    // The same extraction as object_rotate_about_world_axis.
    const double planar = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1]);
    double pitch = std::atan2(-forward[2], planar), yaw = 0, roll = 0;
    if (planar > 1e-6) {
        yaw = std::atan2(forward[1], forward[0]);
        roll = std::atan2(left[2], up[2]);
    } else {
        yaw = std::atan2(-left[0], left[1]);
    }
    const double result[3]{pitch * 180.0 / kQuatPi, yaw * 180.0 / kQuatPi,
                           roll * 180.0 / kQuatPi};
    if (!std::isfinite(result[0]) || !std::isfinite(result[1]) || !std::isfinite(result[2]))
        return false;
    for (int i = 0; i < 3; ++i)
        out[i] = result[i];
    return true;
}

bool trackball_rotate(Quat& q, const std::array<double, 3>& view_up,
                      const std::array<double, 3>& view_right, double dx, double dy,
                      double degrees_per_px) noexcept {
    if (!finite_quat(q) || !std::isfinite(dx) || !std::isfinite(dy) ||
        !std::isfinite(degrees_per_px))
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(view_up[std::size_t(i)]) || !std::isfinite(view_right[std::size_t(i)]))
            return false;
    const double up_length = std::sqrt(view_up[0] * view_up[0] + view_up[1] * view_up[1] +
                                       view_up[2] * view_up[2]);
    const double right_length = std::sqrt(view_right[0] * view_right[0] +
                                          view_right[1] * view_right[1] +
                                          view_right[2] * view_right[2]);
    if (up_length < 1e-9 || right_length < 1e-9)
        return false;
    if (dx == 0.0 && dy == 0.0)
        return true;
    const Quat turn = quat_multiply(quat_axis_angle(view_right, dy * degrees_per_px),
                                    quat_axis_angle(view_up, dx * degrees_per_px));
    const Quat next = quat_normalized(quat_multiply(turn, q));
    if (!finite_quat(next))
        return false;
    q = next;
    return true;
}

bool surface_snap_position(const double base[3], const double* hit, int axis_lock,
                           double out[3]) noexcept {
    if (!out)
        return false;
    if (!base)
        return false;
    for (int i = 0; i < 3; ++i)
        out[i] = base[i];
    if (!hit || axis_lock < -1 || axis_lock > 2)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(base[i]) || !std::isfinite(hit[i]))
            return false;
    const double limit = double(kPositionLimit);
    for (int i = 0; i < 3; ++i)
        if (axis_lock < 0 || axis_lock == i)
            out[i] = std::clamp(hit[i], -limit, limit);
    return true;
}

const char* light_shadow_hint(std::uint32_t wire_type) noexcept {
    switch (wire_type) {
    case kWireOmni:
        return "Props, characters and the world block this light. An omni renders up to six "
               "shadow maps, the most expensive light to shadow.";
    case kWireSpot:
        return "Props, characters and the world block this light. Cones wider than 45\xC2\xB0 "
               "render five shadow maps instead of one.";
    case kWireBarn:
        return "Props, characters and the world block this light through one projector shadow "
               "map.";
    case kWireDirectional:
    case kWireOrtho:
        return "Props, characters and the world block this parallel light through one dynamic "
               "shadow map.";
    default:
        return "Props, characters and the world block this light.";
    }
}

void copy_barn_desc(unsigned char* destination, const unsigned char* source) noexcept {
    if (!destination || !source || destination == source)
        return;
    std::memcpy(destination, source, kBarnDescFlags);
    destination[kBarnDescFlags] = std::uint8_t((destination[kBarnDescFlags] & ~3u) |
                                               (source[kBarnDescFlags] & 3u));
    std::memcpy(destination + 0xF0, source + 0xF0, kBarnDescBytes - 0xF0);
}

bool set_inline_int_attribute(unsigned char* table, std::uint32_t key,
                              std::int32_t value) noexcept {
    if (!table || !key)
        return false;
    for (std::size_t slot = 0; slot < kAttributeInlineSlots; ++slot)
        if (load_u32(table, slot * 4) == key) {
            store_i32(table, kAttributeValues + slot * 4, value);
            return true;
        }
    void* overflow = nullptr;
    std::memcpy(&overflow, table + kAttributeOverflow, sizeof(overflow));
    if (overflow)
        return false;
    for (std::size_t slot = 0; slot < kAttributeInlineSlots; ++slot)
        if (load_u32(table, slot * 4) == 0) {
            // Value first: a reader that finds the key always sees its value.
            store_i32(table, kAttributeValues + slot * 4, value);
            store_u32(table, slot * 4, key);
            return true;
        }
    return false;
}

bool spawnable(const Item& item) noexcept {
    if (item.plume() || item.fog_volume())
        return false;
    return item.is_light || item.has_model();
}

bool build_directional_emitter(const Item& item, float local_floor_z,
                               env::DirectionalEmitter& out) noexcept {
    if (!item.plume() || !item.visible() || !finite3(item.position) || !finite3(item.angles) ||
        !finite3(item.color) || !finite(item.intensity) || !finite(item.radius) ||
        !finite(item.outer_cone) || !finite(item.softness) || !finite(local_floor_z))
        return false;
    Item unit = item;
    unit.scale = 1.0f;
    Transform transform{};
    if (!build_transform(unit, transform))
        return false;
    float direction[3] = {transform.forward[0], transform.forward[1], transform.forward[2]};
    const float length = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] +
                                   direction[2] * direction[2]);
    if (!(length > 1e-6f))
        return false;
    env::DirectionalEmitter emitter{};
    for (int axis = 0; axis < 3; ++axis) {
        emitter.world_pos[axis] = item.position[axis];
        emitter.dir_norm[axis] = direction[axis] / length;
        emitter.color[axis] = std::clamp(item.color[axis], 0.0f, 1.0f);
    }
    emitter.radius = std::clamp(item.radius, kPlumeRadiusMin, kPlumeRadiusMax);
    emitter.jet_speed = std::clamp(item.softness, 0.0f, 1.0f) * kPlumeJetMax;
    emitter.density = std::clamp(item.intensity, 0.0f, kPlumeDensityMax);
    emitter.cone_cos = item.outer_cone >= kPlumeConeMax
                           ? -1.0f
                           : std::cos(std::max(item.outer_cone, kPlumeConeMin) * kDegreesToRadians);
    const float centre = item.position[2] - local_floor_z;
    const float reach = emitter.radius * kPlumeBandReach;
    emitter.height_min = centre - reach;
    emitter.height_max = std::max(emitter.height_min + kPlumeBandMin, centre + reach);
    emitter.active_weight = 1.0f;
    out = emitter;
    return true;
}

std::uint32_t collect_plume_emitters(const Config& config, env::DirectionalEmitter* out,
                                     std::uint32_t capacity) noexcept {
    if (!out)
        return 0;
    capacity = std::min<std::uint32_t>(capacity, env::kMaxFluidEmitters);
    std::uint32_t count = 0;
    for (std::uint32_t index = 0;
         index < std::min<std::uint32_t>(config.count, kMaxItems) && count < capacity; ++index)
        if (build_directional_emitter(config.items[index], 0.0f, out[count]))
            ++count;
    return count;
}

bool build_fog_volume(const Item& item, fog::FogVolume& out) noexcept {
    if (!item.fog_volume() || !item.visible() || !finite3(item.position) || !finite3(item.angles) ||
        !finite3(item.color) || !finite(item.scale) || !finite(item.intensity) ||
        !finite(item.radius) || !finite(item.inner_cone) || !finite(item.outer_cone) ||
        !finite(item.softness) || !finite(item.fog_height_falloff))
        return false;
    Item unit = item;
    unit.scale = 1.0f;
    Transform transform{};
    if (!build_transform(unit, transform))
        return false;
    fog::FogVolume vol{};
    vol.uid = item.uid;
    vol.shape = (item.light_type == kWireSpot) ? fog::Shape::Sphere : fog::Shape::Box;
    for (int axis = 0; axis < 3; ++axis) {
        vol.center[axis] = item.position[axis];
        // Source transform.matrix columns 0, 1, 2 are orthonormal forward, left, up.
        vol.axis_x[axis] = transform.matrix[axis][0];
        vol.axis_y[axis] = transform.matrix[axis][1];
        vol.axis_z[axis] = transform.matrix[axis][2];
        vol.color[axis] = std::clamp(item.color[axis], 0.0f, 1.0f);
    }
    const float sc = std::clamp(item.scale, kScaleMin, kScaleMax);
    const float hx = std::clamp(item.radius, fog::kExtentMin, fog::kExtentMax) * sc;
    const float ay = std::clamp(item.inner_cone, fog::kAspectMin, fog::kAspectMax);
    const float az = std::clamp(item.outer_cone, fog::kAspectMin, fog::kAspectMax);
    vol.half_extents[0] = hx;
    vol.half_extents[1] = std::max(hx * ay, 1.0f);
    vol.half_extents[2] = std::max(hx * az, 1.0f);
    vol.density = std::clamp(item.intensity, fog::kDensityMin, fog::kDensityMax);
    vol.edge_falloff = std::clamp(item.softness, fog::kFalloffMin, fog::kFalloffMax);
    vol.height_falloff = std::clamp(item.fog_height_falloff, fog::kFalloffMin, fog::kFalloffMax);
    vol.active_weight = 1.0f;
    out = vol;
    return true;
}

std::uint32_t collect_fog_volumes(const Config& config, fog::FogVolume* out,
                                  std::uint32_t capacity) noexcept {
    if (!out)
        return 0;
    capacity = std::min<std::uint32_t>(capacity, fog::kMaxFogVolumes);
    std::uint32_t count = 0;
    for (std::uint32_t index = 0;
         index < std::min<std::uint32_t>(config.count, kMaxItems) && count < capacity; ++index)
        if (build_fog_volume(config.items[index], out[count]))
            ++count;
    return count;
}

std::uint32_t collect_fog_scatter_lights(const Config& config, fog::StageLightScatter* out,
                                         std::uint32_t capacity) noexcept {
    if (!out)
        return 0;
    capacity = std::min<std::uint32_t>(capacity, fog::kMaxFogScatterLights);
    std::uint32_t count = 0;
    for (std::uint32_t index = 0;
         index < std::min<std::uint32_t>(config.count, kMaxItems) && count < capacity; ++index) {
        const Item& item = config.items[index];
        if (!item.is_light || !item.visible() || !(item.intensity > 0.001f))
            continue;
        fog::StageLightScatter light{};
        for (int axis = 0; axis < 3; ++axis) {
            light.position[axis] = item.position[axis];
            light.color[axis] = std::clamp(item.color[axis], 0.0f, 1.0f);
        }
        light.radius = std::clamp(item.radius, kRadiusMin, kRadiusMax);
        light.intensity = std::clamp(item.intensity, 0.0f, kIntensityMax);
        out[count++] = light;
    }
    return count;
}

bool resolve_camera_attached_light(Item& item, const double cam_pos[3],
                                   const double cam_angles[3]) noexcept {
    if (!item.is_light || !item.attach_camera() || !cam_pos || !cam_angles)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(cam_pos[i]) || !std::isfinite(cam_angles[i]))
            return false;
    Item cam_basis{};
    for (int i = 0; i < 3; ++i) {
        cam_basis.position[i] = float(cam_pos[i]);
        cam_basis.angles[i] = float(cam_angles[i]);
    }
    cam_basis.scale = 1.0f;
    Transform t{};
    if (!build_transform(cam_basis, t))
        return false;
    // Source matrix columns: col 0 = forward, col 1 = left (-right), col 2 = up.
    const float fwd = item.position[0];
    const float right = item.position[1];
    const float up = item.position[2];
    for (int axis = 0; axis < 3; ++axis) {
        const float wx = float(cam_pos[axis]) + t.matrix[axis][0] * fwd -
                         t.matrix[axis][1] * right + t.matrix[axis][2] * up;
        if (!std::isfinite(wx))
            return false;
        item.position[axis] = std::clamp(wx, -kPositionLimit, kPositionLimit);
    }
    const double local_ang[3] = {item.angles[0], item.angles[1], item.angles[2]};
    const Quat q_cam = quat_from_angles(cam_angles);
    const Quat q_loc = quat_from_angles(local_ang);
    double world_ang[3]{};
    if (!angles_from_quat(quat_multiply(q_cam, q_loc), world_ang))
        return false;
    for (int i = 0; i < 3; ++i)
        item.angles[i] = float(world_ang[i]);
    return true;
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
    if (!item.include_in_players())
        return kNoOwner;
    // Without an explicit target the row joins the Players matte through the
    // reserved sandbox owner; it never aliases a real pawn's cached class.
    return player_handle == kNoOwner ? kSandboxPlayersOwner : player_handle;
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
        bool updated_light = false;
        if (item->is_light) {
            if (!same_transform(current, *item) || !same_light(current, *item) ||
                ((current.flags ^ item->flags) & (kRowShadows | kRowVisible | kRowVolumetricFog)) !=
                    0) {
                add_light(plan, current.uid);
                updated_light = true;
            }
        } else if (!same_transform(current, *item)) {
            add_transform(plan, current.uid);
        }
        if (current.flags != item->flags && !updated_light)
            add_flags(plan, current.uid);
    }
    for (std::uint32_t index = 0; index < desired.count; ++index) {
        const Item& item = desired.items[index];
        if (spawnable(item) && !find_live(live, live_count, item.uid))
            add_create(plan, item.uid);
    }
    return plan;
}

void kelvin_to_rgb(double kelvin, double rgb[3]) noexcept {
    if (!std::isfinite(kelvin))
        kelvin = kKelvinDefault;
    const double temp = std::clamp(kelvin, kKelvinMin, kKelvinMax) / 100.0;
    double red, green, blue;
    if (temp <= 66.0) {
        red = 255.0;
        green = 99.4708025861 * std::log(temp) - 161.1195681661;
    } else {
        red = 329.698727446 * std::pow(temp - 60.0, -0.1332047592);
        green = 288.1221695283 * std::pow(temp - 60.0, -0.0755148492);
    }
    if (temp >= 66.0)
        blue = 255.0;
    else if (temp <= 19.0)
        blue = 0.0;
    else
        blue = 138.5177312231 * std::log(temp - 10.0) - 305.0447927307;
    rgb[0] = std::clamp(red, 0.0, 255.0) / 255.0;
    rgb[1] = std::clamp(green, 0.0, 255.0) / 255.0;
    rgb[2] = std::clamp(blue, 0.0, 255.0) / 255.0;
}

double rgb_to_kelvin(const double rgb[3]) noexcept {
    auto channel = [](double value) {
        return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0.0;
    };
    const double ratio = channel(rgb[2]) / std::max(channel(rgb[0]), 1e-6);
    double low = kKelvinMin, high = kKelvinMax;
    for (int step = 0; step < 48; ++step) {
        const double middle = (low + high) * 0.5;
        double probe[3];
        kelvin_to_rgb(middle, probe);
        if (probe[2] / std::max(probe[0], 1e-6) < ratio)
            low = middle;
        else
            high = middle;
    }
    return (low + high) * 0.5;
}

float srgb_to_linear(float channel) noexcept {
    if (!std::isfinite(channel))
        return 0.0f;
    const float c = std::clamp(channel, 0.0f, 1.0f);
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

namespace {
bool has_disp32(const unsigned char* body, std::size_t size, std::uint32_t disp,
                std::size_t* first_offset = nullptr) noexcept {
    if (!body || size < 4)
        return false;
    const unsigned char needle[4] = {
        static_cast<unsigned char>(disp & 0xFFu),
        static_cast<unsigned char>((disp >> 8) & 0xFFu),
        static_cast<unsigned char>((disp >> 16) & 0xFFu),
        static_cast<unsigned char>((disp >> 24) & 0xFFu),
    };
    for (std::size_t i = 0; i + 4 <= size; ++i) {
        if (body[i] == needle[0] && body[i + 1] == needle[1] && body[i + 2] == needle[2] &&
            body[i + 3] == needle[3]) {
            if (first_offset)
                *first_offset = i;
            return true;
        }
    }
    return false;
}

bool has_hash_dirty_pair(const unsigned char* body, std::size_t size) noexcept {
    if (!body || size < 12)
        return false;
    const unsigned char hash_disp[4] = {
        static_cast<unsigned char>(kDecalTransformHash & 0xFFu),
        static_cast<unsigned char>((kDecalTransformHash >> 8) & 0xFFu),
        static_cast<unsigned char>((kDecalTransformHash >> 16) & 0xFFu),
        static_cast<unsigned char>((kDecalTransformHash >> 24) & 0xFFu),
    };
    const unsigned char dirty_disp[4] = {
        static_cast<unsigned char>(kDecalDirty & 0xFFu),
        static_cast<unsigned char>((kDecalDirty >> 8) & 0xFFu),
        static_cast<unsigned char>((kDecalDirty >> 16) & 0xFFu),
        static_cast<unsigned char>((kDecalDirty >> 24) & 0xFFu),
    };
    for (std::size_t i = 0; i + 4 <= size; ++i) {
        if (body[i] != hash_disp[0] || body[i + 1] != hash_disp[1] ||
            body[i + 2] != hash_disp[2] || body[i + 3] != hash_disp[3])
            continue;
        const std::size_t window_end = std::min(size, i + 20);
        for (std::size_t j = i + 4; j + 4 <= window_end; ++j) {
            if (body[j] == dirty_disp[0] && body[j + 1] == dirty_disp[1] &&
                body[j + 2] == dirty_disp[2] && body[j + 3] == dirty_disp[3])
                return true;
        }
    }
    return false;
}

bool valid_aabb(const float mins[3], const float maxs[3], float max_extent) noexcept {
    if (!mins || !maxs)
        return false;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(mins[i]) || !std::isfinite(maxs[i]))
            return false;
        if (std::abs(mins[i]) > kPositionLimit || std::abs(maxs[i]) > kPositionLimit)
            return false;
        if (mins[i] > maxs[i])
            return false;
        if (maxs[i] - mins[i] > max_extent)
            return false;
    }
    return true;
}
} // namespace

bool drop_update_offsets_sane(const unsigned char* body, std::size_t size) noexcept {
    if (!body || size < kDropUpdateOffsetScanBytes)
        return false;
    return has_disp32(body, size, std::uint32_t(kDecalOwner)) &&
           has_disp32(body, size, std::uint32_t(kDecalBox1Mins)) &&
           has_disp32(body, size, std::uint32_t(kDecalBox1Maxs)) &&
           has_hash_dirty_pair(body, size);
}

bool drop_shadow_decal_sane(const float box_mins[3], const float box_maxs[3],
                            std::uint8_t dirty_byte, const float* owner_mins,
                            const float* owner_maxs) noexcept {
    if (dirty_byte > 1u)
        return false;
    if (!valid_aabb(box_mins, box_maxs, kDropShadowMaxBoxExtent))
        return false;
    if (owner_mins && owner_maxs) {
        if (!valid_aabb(owner_mins, owner_maxs, kDropShadowMaxBoxExtent))
            return false;
        for (int i = 0; i < 3; ++i) {
            const float decal_center = 0.5f * (box_mins[i] + box_maxs[i]);
            const float owner_center = 0.5f * (owner_mins[i] + owner_maxs[i]);
            if (std::abs(decal_center - owner_center) > kDropShadowMaxBoxExtent)
                return false;
        }
    }
    return true;
}

bool light_needs_shadow_refresh(const Item& item) noexcept {
    return item.is_light && !item.plume() && item.visible() && item.cast_shadows() &&
           !item.attach_camera();
}

bool light_shadow_geometry_changed(const LiveItem& live, const Item& desired) noexcept {
    if (!live.is_light || !desired.is_light)
        return false;
    if (live.light_type != desired.light_type)
        return true;
    for (int axis = 0; axis < 3; ++axis) {
        if (live.position[axis] != desired.position[axis] ||
            live.angles[axis] != desired.angles[axis])
            return true;
    }
    if (live.scale != desired.scale || live.radius != desired.radius ||
        live.inner_cone != desired.inner_cone || live.outer_cone != desired.outer_cone ||
        live.softness != desired.softness || live.soft_y != desired.soft_y ||
        live.luminaire_scale != desired.luminaire_scale)
        return true;
    const bool was_shadowing =
        ((live.flags & kRowVisible) != 0) && ((live.flags & kRowShadows) != 0);
    const bool now_shadowing = desired.visible() && desired.cast_shadows();
    return !was_shadowing && now_shadowing;
}

void arm_shadow_refresh(ShadowRefreshState& state, double now_s, double delay_s) noexcept {
    if (!std::isfinite(now_s) || !std::isfinite(delay_s) || delay_s < 0.0)
        return;
    state.pending = true;
    state.deadline_s = now_s + delay_s;
}

void clear_shadow_refresh(ShadowRefreshState& state) noexcept {
    state.pending = false;
    state.deadline_s = 0.0;
}

bool advance_shadow_refresh(ShadowRefreshState& state, double now_s, bool dragging_light,
                            bool suppress_playback, double delay_s) noexcept {
    if (!state.pending)
        return false;
    if (!std::isfinite(now_s) || !std::isfinite(delay_s) || delay_s < 0.0)
        return false;
    if (dragging_light || suppress_playback) {
        state.deadline_s = now_s + delay_s;
        return false;
    }
    return now_s >= state.deadline_s;
}

} // namespace dolly::scene_sandbox
