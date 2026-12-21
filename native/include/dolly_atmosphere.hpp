#pragma once
// The shot's atmosphere: an RGBA fog layer and a swapped sky, the editor block that
// carries them, and the sky images the game builds or loads (procedural skies, the
// stock sky cache and custom panoramas).
//
// dolly/weather.py (ATMO_WIRE_*, the fog and sky ranges) and dolly/skybox.py (the sky
// order and the cache file) mirror this header; tests assert they stay in step. Both
// work with the weather Off, and their defaults change nothing. Do not wrap this header
// in a namespace named `dolly`.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace atmosphere {

constexpr float kFogColorDefault[3] = {0.72f, 0.78f, 0.86f};
constexpr float kSkyTintDefault[3] = {1.0f, 1.0f, 1.0f};
constexpr float kFogAlphaMin = 0.0f, kFogAlphaMax = 1.0f;
constexpr float kFogStartMin = 0.0f, kFogStartMax = 20000.0f;
constexpr float kFogEndMin = 100.0f, kFogEndMax = 40000.0f;
constexpr float kFogStartDefault = 200.0f, kFogEndDefault = 4000.0f;
constexpr float kSkyYawMin = 0.0f, kSkyYawMax = 360.0f;
constexpr float kSkyExposureMin = 0.1f, kSkyExposureMax = 4.0f;
constexpr float kFogHeightFalloff = 1.0f / 900.0f;

enum class SkyKind : std::uint32_t {
    Off = 0,
    Procedural = 1,
    Stock = 2,      // a stock Deadlock sky from its cache file (kStockSkies)
    Custom = 3,
};

constexpr std::uint32_t kProceduralSkyCount = 5;
constexpr std::uint32_t kStockSkyCount = 13;
constexpr std::uint32_t kSkyChoiceCount = 1 + kProceduralSkyCount + kStockSkyCount + 1;
extern const char* const kProceduralSkies[kProceduralSkyCount];
extern const char* const kStockSkies[kStockSkyCount];
const char* choice_label(std::uint32_t index) noexcept;
std::uint32_t choice_of(SkyKind kind, std::uint32_t index) noexcept;

constexpr char kWireMagic[8] = {'D', 'L', 'Y', 'A', 'T', 'M', 'O', '1'};
constexpr std::uint32_t kWireAbi = 1;
constexpr std::uint32_t kFlagFog = 1;
constexpr std::uint32_t kFlagSky = 2;
constexpr std::uint32_t kFlagClearIndoors = 4;
constexpr std::size_t kPathBytes = 520;
// Seqlocked (magic at 0, sequence at 8, ABI at 12) in the mapping tail after the
// cinematography block (which ends at 2 MiB + 60204), before the scene sandbox page.
constexpr std::size_t kWireOffset = 2 * 1024 * 1024 + 60416;
#pragma pack(push, 1)
struct Wire {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t sky_kind;
    std::uint32_t sky_index;
    float fog_color[3];
    float fog_alpha;
    float fog_start;
    float fog_end;
    float sky_yaw;
    float sky_exposure;
    // The stock sky cache file or the custom image (UTF-8, NUL-terminated); empty for
    // procedural skies.
    char sky_path[kPathBytes];
};
#pragma pack(pop)
static_assert(sizeof(Wire) == 580, "Python atmosphere wire layout must match");
static_assert(offsetof(Wire, sequence) == 8, "Seqlocked block layout");
static_assert(offsetof(Wire, fog_color) == 28, "Python atmosphere wire layout must match");
static_assert(kWireOffset >= 2 * 1024 * 1024 + 60128 + 76, "Atmosphere follows the cinema block");
static_assert(kWireOffset + sizeof(Wire) <= 2 * 1024 * 1024 + 61440,
              "Atmosphere block fits before the scene sandbox page");

// Sidecar block for additive atmosphere fields (sky tint), placed cleanly after
// the 580-byte DLYATMO1 block and before the scene sandbox page at 2 MiB + 61440.
constexpr char kWireExtMagic[8] = {'D', 'L', 'Y', 'A', 'T', 'M', 'X', '1'};
constexpr std::uint32_t kWireExtAbi = 1;
constexpr std::size_t kWireExtOffset = 2 * 1024 * 1024 + 61008;
#pragma pack(push, 1)
struct WireExt {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    float sky_tint[3];
};
#pragma pack(pop)
static_assert(sizeof(WireExt) == 28, "Python atmosphere ext wire layout must match");
static_assert(offsetof(WireExt, sequence) == 8, "Seqlocked ext block layout");
static_assert(kWireExtOffset >= kWireOffset + sizeof(Wire),
              "Atmosphere ext block follows the primary atmosphere block");
static_assert(kWireExtOffset + sizeof(WireExt) <= 2 * 1024 * 1024 + 61440,
              "Atmosphere ext block fits before the scene sandbox page");

struct Settings {
    float fog_color[3] = {kFogColorDefault[0], kFogColorDefault[1], kFogColorDefault[2]};
    float fog_alpha = 0.0f;
    float fog_start = kFogStartDefault;
    float fog_end = kFogEndDefault;
    bool fog_clear_indoors = false;
    SkyKind sky_kind = SkyKind::Off;
    std::uint32_t sky_index = 0;
    float sky_yaw = 0.0f;
    float sky_exposure = 1.0f;
    float sky_tint[3] = {kSkyTintDefault[0], kSkyTintDefault[1], kSkyTintDefault[2]};
    std::string sky_path;

    bool fog_on() const noexcept { return fog_alpha > 0.0f; }
    bool sky_on() const noexcept { return sky_kind != SkyKind::Off; }
    bool active() const noexcept { return fog_on() || sky_on(); }
};

Wire encode(const Settings& settings, std::uint32_t sequence) noexcept;
// Rejects a wrong magic or ABI, unknown flags or sky kind, an index out of its list, flags
// that disagree with the values, any value that is not finite or lies outside its range,
// a fog end not past its start, a path that is not NUL-terminated, and a stock or custom
// sky without a path. A zeroed block (nothing published yet) is rejected the same way.
std::optional<Settings> decode(const Wire& wire);
WireExt encode_ext(const float sky_tint[3], std::uint32_t sequence) noexcept;
bool decode_ext(const WireExt& wire, float out_sky_tint[3]) noexcept;

bool valid_panel_value(unsigned index, double value) noexcept;
bool valid_fog_color(const double pose[7]) noexcept;

float fog_amount(const Settings& settings, float distance, float rise) noexcept;

struct Image {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<float> rgba;
};
Image procedural_sky(std::uint32_t index, std::uint32_t width = 1024, std::uint32_t height = 512);
bool parse_hdr(const std::uint8_t* data, std::size_t size, Image& out, std::string* error = nullptr);

// The stock sky cache file (dolly/skybox.py): "DLYSKY01", format, face size, mip count,
// face count, source length (u32 each), then every mip from the largest, six faces each,
// as BC6H unsigned blocks.
constexpr char kCacheMagic[8] = {'D', 'L', 'Y', 'S', 'K', 'Y', '0', '1'};
constexpr std::uint32_t kCacheFormatBc6hCube = 1;
struct Cube {
    std::uint32_t face = 0;
    std::uint32_t mips = 0;
    // Byte offset of (mip, face) block data in `data`, mip-major.
    std::vector<std::size_t> offsets;
    std::vector<std::uint8_t> data;
    std::size_t mip_bytes(std::uint32_t mip) const noexcept;
    std::uint32_t mip_size(std::uint32_t mip) const noexcept;
};
bool parse_cache(const std::uint8_t* data, std::size_t size, Cube& out,
                 std::string* error = nullptr);

std::uint16_t to_half(float value) noexcept;

}
