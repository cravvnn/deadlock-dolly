#pragma once
// Stock VPK model catalog for the Scene sandbox asset browser.
//
// The Python editor scans Deadlock's stock pak01_dir.vpk and writes a plain
// index beside its thumbnail cache (docs/internal/SCENE_SANDBOX_WIRE.md):
//
//   vpk_models.idx   UTF-8, LF, tab separated
//     line 1: DLYVMIDX <format=1> <vpk_bytes> <vpk_mtime_ns> <row_count> <vpk_path>
//     line n: <id> <category> <favorite 0|1> <display_name> <vmdl_path> <thumb_relpath>
//
// This unit owns the pure parser, the drawer's filter/search and the throttled
// reload cache. The Windows half (dolly_sandbox_catalog_win.cpp) turns the
// 96x96 PNG thumbnails into a bounded LRU of DX11 shader resource views. The
// parser never touches D3D, the filesystem beyond one read, or the engine, so
// it is unit-tested on every platform.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct ID3D11Device;
struct ID3D11ShaderResourceView;

namespace dolly::sandbox_catalog {

inline constexpr char kIndexFile[] = "vpk_models.idx";
inline constexpr char kThumbDir[] = "thumbs";
inline constexpr char kLightThumbDir[] = "thumbs/lights";
inline constexpr char kHeaderMagic[] = "DLYVMIDX";
inline constexpr std::uint32_t kFormat = 2;
inline constexpr std::uint32_t kFormatMin = 1;
// Format 3 adds the Characters category (hero and NPC bodies). Format 4
// names hero bodies with their official Deadlock names (row layout unchanged).
inline constexpr std::uint32_t kFormatMax = 4;
inline constexpr std::size_t kMaxRows = 200000;
inline constexpr std::size_t kMaxIndexBytes = 64 * 1024 * 1024;
inline constexpr std::size_t kMaxNameBytes = 160;
inline constexpr std::size_t kMaxModelBytes = 255;
inline constexpr std::size_t kMaxThumbBytes = 260;

// dolly/vpk_models.py CATEGORIES, in wire order (the display strings are the
// same as the Python names).
enum class Category : std::uint32_t {
    Props = 0,
    Street,
    Architecture,
    Vehicles,
    Foliage,
    Misc,
    Characters,
    Count
};
inline constexpr std::uint32_t kCategoryCount = 7;
constexpr const char* kCategoryNames[kCategoryCount] = {
    "Props", "Street", "Architecture", "Vehicles", "Foliage", "Misc", "Characters"};
bool parse_category(std::string_view text, Category& out) noexcept;
const char* category_name(Category category) noexcept;

enum class Filter : std::uint32_t {
    All = 0,
    Favorites,
    Props,
    Street,
    Architecture,
    Vehicles,
    Foliage,
    Misc,
    Characters,
    Count
};
inline constexpr std::uint32_t kFilterCount = 9;
inline constexpr std::uint32_t kPropFilterCount = 8;
constexpr const char* kFilterLabels[kFilterCount] = {
    "All",      "Favorites", "Props", "Street",    "Architecture",
    "Vehicles", "Foliage",   "Misc",  "Characters"};
bool filter_matches(Filter filter, const struct Row& row) noexcept;

enum class CharFilter : std::uint32_t {
    All = 0,
    Favorites,
    Heroes,
    Modded,
    Legacy,
    Weapons,
    Npcs,
    Count
};
inline constexpr std::uint32_t kCharFilterCount = 7;
constexpr const char* kCharFilterLabels[kCharFilterCount] = {
    "All", "Favorites", "Heroes", "Modded", "WIP / Legacy", "Weapons & Gear", "NPCs & Bosses"};
CharFilter classify_character(std::string_view model) noexcept;
bool char_filter_matches(CharFilter filter, const struct Row& row) noexcept;
bool character_model(std::string_view model) noexcept;
std::string hero_codename(std::string_view model);
std::vector<std::string_view> hero_search_aliases(std::string_view codename);
std::string tooltip_alias(std::string_view name, std::string_view model);
std::string tooltip_alias(const struct Row& row);

// Wire light order from scene_sandbox::kWire* and dolly/vpk_thumbnails.py.
inline constexpr std::uint32_t kLightTypeCount = 5;
constexpr const char* kLightTypes[kLightTypeCount] = {"omni", "spot", "directional", "ortho",
                                                      "barn"};
constexpr const char* kLightLabels[kLightTypeCount] = {"Omni", "Spot", "Directional", "Ortho",
                                                       "Barn"};
const char* light_label(std::uint32_t type) noexcept;
const char* light_type(std::uint32_t type) noexcept;
std::string light_thumb_relpath(std::uint32_t type);

struct Row {
    std::uint32_t id = 0;
    Category category = Category::Misc;
    bool favorite = false;
    std::string name;
    std::string model;
    std::string thumb;
    std::string mod_pack;
    std::string haystack;
};

struct Catalog {
    std::string cache_dir;
    std::string vpk_path;
    std::uint64_t vpk_bytes = 0;
    std::uint64_t vpk_mtime_ns = 0;
    std::uint32_t declared_count = 0;
    std::vector<Row> rows;
    bool loaded = false;

    void clear() noexcept;
};

bool parse(std::string_view text, Catalog& out);

bool matches(const Row& row, std::string_view lowered) noexcept;

// Case-insensitive multi-token search plus the category/Favorites filter, in
// catalog order. `out` is cleared first. `limit` 0 means no limit.
struct Query {
    std::string text;
    Filter filter = Filter::All;
    bool exclude_characters = false;
};
void search(const Catalog& catalog, const Query& query, std::vector<std::uint32_t>& out,
            std::size_t limit = 0);
void search_characters(const Catalog& catalog, std::string_view text, CharFilter filter,
                       std::vector<std::uint32_t>& out, std::size_t limit = 0);

std::string lower_ascii(std::string_view text);

class Cache {
public:
    bool update(std::string_view cache_dir, double now) noexcept;
    const Catalog& catalog() const noexcept { return catalog_; }
    const std::string& cache_dir() const noexcept { return cache_dir_; }
    std::uint64_t generation() const noexcept { return generation_; }
    bool loaded() const noexcept { return catalog_.loaded; }
    void reset() noexcept;

    static constexpr double kCheckSeconds = 1.0;

private:
    std::string cache_dir_;
    Catalog catalog_;
    std::uint64_t generation_ = 0;
    std::uint64_t stamp_size_ = 0;
    std::int64_t stamp_mtime_ = 0;
    bool have_stamp_ = false;
    double next_check_ = 0;
    bool have_next_check_ = false;
    double last_now_ = -1;
};

#ifdef _WIN32
// Lazy DX11 thumbnail cache. The overlay's device lifetime owns every SRV:
// attach() once after device creation and release_device_resources() from the
// teardown path, so a reset leaves no D3D11 reference behind. All calls happen
// on the overlay render thread under its render lock.
namespace textures {
struct Stats {
    std::uint32_t entries = 0;
    std::uint32_t loads = 0;
    std::uint32_t misses = 0;
    std::uint32_t evictions = 0;
};
inline constexpr std::size_t kMaxTextures = 128;
void attach(ID3D11Device* device) noexcept;
void release_device_resources() noexcept;
// `relpath` is relative to `cache_dir` (both UTF-8). Returns the cached SRV, or
// null while the PNG is missing/undecodable. Disk presence is re-checked at a
// bounded rate so a thumbnail generated later appears without a stall.
ID3D11ShaderResourceView* find(std::string_view cache_dir,
                               std::string_view relpath) noexcept;
bool request_missing(std::string_view cache_dir, std::string_view relpath) noexcept;
Stats stats() noexcept;
}
#endif

// Pose Library index for the Rig drawer (dolly/pose_library.py writes it):
//
//   poses.idx   UTF-8, LF, tab separated
//     line 1: DLYPLIB1 <format=1> <row_count>
//     line n: <id> <builtin 0|1> <name>
//
// Built-ins (ids 0..5) come first, then saved poses (ids 100..65535). The
// drawer lists the six built-in names when the index does not exist yet.
namespace poses {
inline constexpr char kIndexFile[] = "poses.idx";
inline constexpr char kMagic[] = "DLYPLIB1";
inline constexpr std::uint32_t kFormat = 1;
inline constexpr std::uint32_t kMaxId = 65535;
inline constexpr std::size_t kMaxRows = 256;
inline constexpr std::size_t kMaxNameBytes = 255;
inline constexpr std::size_t kMaxIndexBytes = 256 * 1024;
inline constexpr std::size_t kBuiltinCount = 6;
constexpr const char* kBuiltinNames[kBuiltinCount] = {
    "Heroic Stance", "Action Sprint", "Guard Ready", "Casual Wave", "Dramatic Look Back",
    "Arms Crossed"};

struct Entry {
    std::uint32_t id = 0;
    bool builtin = false;
    std::string name;
};
bool parse(std::string_view text, std::vector<Entry>& out);
std::vector<Entry> builtins();
// DOLLY_POSE_LIBRARY_DIR, else %LOCALAPPDATA%\DeadlockDolly\pose_library
// (UTF-8; empty when neither is set).
std::string default_dir();

class PoseCache {
public:
    bool update(std::string_view dir, double now) noexcept;
    void force_check() noexcept;
    void refresh_soon(double now) noexcept;
    const std::vector<Entry>& entries() const noexcept { return entries_; }
    bool from_file() const noexcept { return from_file_; }
    std::uint64_t generation() const noexcept { return generation_; }

    static constexpr double kCheckSeconds = 1.0;
    static constexpr double kBurstCheckSeconds = 0.05;
    static constexpr double kBurstWindowSeconds = 1.0;

private:
    std::string dir_;
    std::vector<Entry> entries_ = builtins();
    bool from_file_ = false;
    std::uint64_t generation_ = 0;
    std::uint64_t stamp_size_ = 0;
    std::int64_t stamp_mtime_ = 0;
    bool have_stamp_ = false;
    bool have_dir_ = false;
    bool force_check_ = false;
    double next_check_ = 0;
    double burst_until_ = -1;
    double last_now_ = -1;
};
}

// Stock particle effects for the Anim dock's Browse FX popup. The editor
// (dolly/vpk_particles.py) scans pak01_dir.vpk and writes, beside the model
// index:
//
//   vpk_particles.idx   UTF-8, LF, tab separated
//     line 1: DLYVPIDX <format=1> <vpk_bytes> <vpk_mtime_ns> <row_count> <vpk_path>
//     line n: <id = n - 2> <category> <favorite 0|1> <display_name> <vpcf_path>
//
// The row id is the line order and is what SceneAnimFxAdd sends.
namespace particles {
inline constexpr char kIndexFile[] = "vpk_particles.idx";
inline constexpr char kParticleThumbDir[] = "thumbs/particles";
inline constexpr char kMagic[] = "DLYVPIDX";
inline constexpr std::uint32_t kFormatMin = 1;
inline constexpr std::uint32_t kFormat = 2;
inline constexpr std::size_t kMaxRows = 200000;
inline constexpr std::size_t kMaxNameBytes = 255;
inline constexpr std::size_t kMaxIndexBytes = 64u * 1024u * 1024u;
inline constexpr std::size_t kCategoryCount = 5;
inline constexpr const char* kCategories[kCategoryCount] = {"Abilities", "Weapons",
                                                            "Environment", "Items", "NPC"};
inline constexpr std::size_t kFilterCount = kCategoryCount + 2;
inline constexpr const char* kFilters[kFilterCount] = {
    "All", "Favorites", "Abilities", "Weapons", "Environment", "Items", "NPC"};

struct ParticleRow {
    std::uint32_t id = 0;
    std::uint8_t category = 0;
    bool favorite = false;
    std::string name;
    std::string path;
    std::string thumb;
};
std::string thumb_relpath(std::string_view vpcf_path);
struct ParticleCatalog {
    std::uint64_t vpk_bytes = 0;
    std::int64_t vpk_mtime_ns = 0;
    std::string vpk;
    std::vector<ParticleRow> rows;
};
bool parse(std::string_view text, ParticleCatalog& out);
std::vector<std::uint32_t> filter(const ParticleCatalog& catalog, std::string_view query,
                                  std::size_t which);
// DOLLY_PARTICLE_CATALOG_DIR, else the model index's directory,
// %LOCALAPPDATA%/DeadlockDolly/cache/scene_sandbox (UTF-8; empty when
// neither is set).
std::string default_dir();

class ParticleCache {
public:
    bool update(std::string_view dir, double now) noexcept;
    void force_check() noexcept;
    const ParticleCatalog& catalog() const noexcept { return catalog_; }
    bool loaded() const noexcept { return loaded_; }
    std::uint64_t generation() const noexcept { return generation_; }

    static constexpr double kCheckSeconds = 1.0;

private:
    std::string dir_;
    ParticleCatalog catalog_;
    bool loaded_ = false;
    std::uint64_t generation_ = 0;
    std::uint64_t stamp_size_ = 0;
    std::int64_t stamp_mtime_ = 0;
    bool have_stamp_ = false;
    bool have_dir_ = false;
    bool force_check_ = false;
    double next_check_ = 0;
    double last_now_ = -1;
};
}

}

namespace dolly {
using SandboxCatalog = sandbox_catalog::Catalog;
using SandboxCatalogRow = sandbox_catalog::Row;
}
