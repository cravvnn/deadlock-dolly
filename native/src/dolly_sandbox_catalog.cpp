#include "dolly_sandbox_catalog.hpp"
#include "dolly_stage_fx.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace dolly::sandbox_catalog {
namespace {

bool is_digit(char ch) noexcept {
    return ch >= '0' && ch <= '9';
}

bool parse_u64(std::string_view text, std::uint64_t& out) noexcept {
    if (text.empty() || text.size() > 20)
        return false;
    std::uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size())
        return false;
    out = value;
    return true;
}

bool parse_u32(std::string_view text, std::uint32_t& out) noexcept {
    std::uint64_t value = 0;
    if (!parse_u64(text, value) || value > 0xFFFFFFFFu)
        return false;
    out = std::uint32_t(value);
    return true;
}

// Split once, no allocation: index lines carry 6 fields (plus optional 7th mod_pack).
struct Fields {
    std::string_view field[7];
    std::size_t count = 0;
    bool overflow = false;
};

Fields split_fields(std::string_view line) noexcept {
    Fields fields;
    std::size_t start = 0;
    for (std::size_t index = 0; index <= line.size(); ++index) {
        if (index == line.size() || line[index] == '\t') {
            if (fields.count == 7) {
                fields.overflow = true;
                return fields;
            }
            fields.field[fields.count++] = line.substr(start, index - start);
            start = index + 1;
        }
    }
    return fields;
}

bool printable(std::string_view text) noexcept {
    for (char ch : text) {
        const auto value = static_cast<unsigned char>(ch);
        if (value < 0x20 || value == 0x7F)
            return false;
    }
    return true;
}

// Mirrors dolly/vpk_models.py is_placeable() for the parts native can check
// without the VPK: a stock compiled model path under models/.
bool valid_model_path(std::string_view path) noexcept {
    if (path.empty() || path.size() > kMaxModelBytes || !printable(path))
        return false;
    constexpr std::string_view suffix = ".vmdl_c";
    constexpr std::string_view prefix = "models/";
    if (path.size() <= suffix.size() || path.substr(path.size() - suffix.size()) != suffix)
        return false;
    if (path.size() <= prefix.size() || path.substr(0, prefix.size()) != prefix)
        return false;
    if (path.find('\\') != std::string_view::npos || path.find("//") != std::string_view::npos ||
        path.find("/./") != std::string_view::npos || path.find("/../") != std::string_view::npos)
        return false;
    if (path == "models/error.vmdl_c" || path == "error.vmdl_c")
        return false;
    return true;
}

// "thumbs/<16 lowercase hex>.png" exactly as dolly/vpk_models.py writes it.
bool valid_thumb_path(std::string_view path) noexcept {
    constexpr std::string_view prefix = "thumbs/";
    constexpr std::string_view suffix = ".png";
    if (path.size() != prefix.size() + 16 + suffix.size())
        return false;
    if (path.substr(0, prefix.size()) != prefix ||
        path.substr(path.size() - suffix.size()) != suffix)
        return false;
    for (std::size_t index = prefix.size(); index < prefix.size() + 16; ++index) {
        const char ch = path[index];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
            return false;
    }
    return true;
}

bool parse_header(std::string_view line, Catalog& out) noexcept {
    const Fields fields = split_fields(line);
    if (fields.overflow || fields.count != 6 || fields.field[0] != kHeaderMagic)
        return false;
    std::uint32_t format = 0;
    if (!parse_u32(fields.field[1], format) || format < kFormatMin || format > kFormatMax)
        return false;
    if (!parse_u64(fields.field[2], out.vpk_bytes) ||
        !parse_u64(fields.field[3], out.vpk_mtime_ns) ||
        !parse_u32(fields.field[4], out.declared_count))
        return false;
    if (out.declared_count > kMaxRows)
        return false;
    if (fields.field[5].empty() || fields.field[5].size() > 4096 ||
        !printable(fields.field[5]))
        return false;
    out.vpk_path.assign(fields.field[5]);
    return true;
}

bool parse_row(std::string_view line, std::uint32_t index, Row& out) noexcept {
    const Fields fields = split_fields(line);
    if (fields.overflow || (fields.count != 6 && fields.count != 7))
        return false;
    std::uint32_t id = 0;
    if (!parse_u32(fields.field[0], id) || id != index)
        return false;
    Category category = Category::Misc;
    if (!parse_category(fields.field[1], category))
        return false;
    const std::string_view favorite = fields.field[2];
    if (favorite != "0" && favorite != "1")
        return false;
    const std::string_view name = fields.field[3];
    if (name.empty() || name.size() > kMaxNameBytes || !printable(name))
        return false;
    const std::string_view model = fields.field[4];
    if (!valid_model_path(model))
        return false;
    const std::string_view thumb = fields.field[5];
    if (!valid_thumb_path(thumb))
        return false;
    std::string_view mod_pack;
    if (fields.count == 7) {
        mod_pack = fields.field[6];
        if (mod_pack.size() > 128 || !printable(mod_pack))
            return false;
    }
    out.id = id;
    out.category = category;
    out.favorite = favorite == "1";
    out.name.assign(name);
    out.model.assign(model);
    out.thumb.assign(thumb);
    out.mod_pack.assign(mod_pack);
    out.haystack = lower_ascii(name) + " " + lower_ascii(model);
    if (category == Category::Characters) {
        for (const std::string_view alias : hero_search_aliases(hero_codename(model))) {
            out.haystack.push_back(' ');
            out.haystack.append(alias);
        }
    }
    if (!mod_pack.empty()) {
        out.haystack.push_back(' ');
        out.haystack += lower_ascii(mod_pack);
        out.haystack += " mod";
    }
    return true;
}

} // namespace

void Catalog::clear() noexcept {
    cache_dir.clear();
    vpk_path.clear();
    vpk_bytes = vpk_mtime_ns = 0;
    declared_count = 0;
    rows.clear();
    loaded = false;
}

bool parse_category(std::string_view text, Category& out) noexcept {
    for (std::uint32_t index = 0; index < kCategoryCount; ++index)
        if (text == kCategoryNames[index]) {
            out = static_cast<Category>(index);
            return true;
        }
    return false;
}

const char* category_name(Category category) noexcept {
    const auto index = static_cast<std::uint32_t>(category);
    return index < kCategoryCount ? kCategoryNames[index] : kCategoryNames[kCategoryCount - 1];
}

bool filter_matches(Filter filter, const Row& row) noexcept {
    switch (filter) {
    case Filter::All:
        return true;
    case Filter::Favorites:
        return row.favorite;
    case Filter::Props:
    case Filter::Street:
    case Filter::Architecture:
    case Filter::Vehicles:
    case Filter::Foliage:
    case Filter::Misc:
    case Filter::Characters:
        return row.category == static_cast<Category>(static_cast<std::uint32_t>(filter) -
                                                     static_cast<std::uint32_t>(Filter::Props));
    default:
        return true;
    }
}

bool character_model(std::string_view model) noexcept {
    std::string norm = lower_ascii(model);
    for (char& ch : norm)
        if (ch == '\\')
            ch = '/';
    if (norm.rfind("models/dolly_stock/", 0) == 0)
        norm.erase(7, 12); // "models/dolly_stock/..." -> "models/..."
    static constexpr std::string_view kPrefixes[]{"models/heroes/", "models/heroes_wip/",
                                                  "models/heroes_staging/", "models/npc/",
                                                  "models/npc_units/"};
    bool under_prefix = false;
    for (const std::string_view prefix : kPrefixes) {
        if (norm.size() >= prefix.size() && norm.compare(0, prefix.size(), prefix) == 0) {
            under_prefix = true;
            break;
        }
    }
    if (!under_prefix)
        return false;
    // Exclude static boneless UI/helper meshes under hero folders (e.g.
    // familiar/helper/familiar_helper_hero_select.vmdl_c).
    if (norm.find("/helper/") != std::string::npos ||
        norm.find("_hero_select") != std::string::npos)
        return false;
    return true;
}

CharFilter classify_character(std::string_view model) noexcept {
    std::string lo = lower_ascii(model);
    for (char& ch : lo)
        if (ch == '\\')
            ch = '/';
    if (lo.rfind("models/dolly_stock/", 0) == 0)
        lo.erase(7, 12);
    if (lo.rfind("models/npc/", 0) == 0 || lo.rfind("models/npc_units/", 0) == 0)
        return CharFilter::Npcs;
    // Strip .vmdl_c / .vmdl to inspect stem and hero folder.
    std::string_view view(lo);
    if (view.size() > 7 && view.substr(view.size() - 7) == ".vmdl_c")
        view.remove_suffix(7);
    else if (view.size() > 5 && view.substr(view.size() - 5) == ".vmdl")
        view.remove_suffix(5);
    const std::size_t slash = view.rfind('/');
    const std::string_view stem = slash == std::string_view::npos ? view : view.substr(slash + 1);

    // Current playable Deadlock hero main body paths (matched cleanly against
    // models/heroes_wip and models/heroes_staging so legacy duplicates don't mix).
    static constexpr std::string_view kCurrentHeroPaths[]{
        "models/heroes_wip/abrams/abrams",
        "models/heroes_staging/archer/archer",
        "models/heroes_staging/astro/astro",
        "models/heroes_staging/bebop/bebop",
        "models/heroes_wip/bookworm/bookworm",
        "models/heroes_staging/chrono/chrono",
        "models/heroes_staging/digger/digger",
        "models/heroes_wip/doorman_v2/doorman",
        "models/heroes_wip/drifter/drifter",
        "models/heroes_wip/dynamo/dynamo",
        "models/heroes_wip/familiar/familiar",
        "models/heroes_wip/familiar/familiar_wip",
        "models/heroes_wip/fencer/fencer",
        "models/heroes_wip/frank/frank",
        "models/heroes_wip/geist/geist",
        "models/heroes_staging/gigawatt_prisoner/gigawatt_prisoner",
        "models/heroes_staging/haze/haze",
        "models/heroes_staging/hornet_v3/hornet",
        "models/heroes_wip/inferno/inferno",
        "models/heroes_wip/ivy/ivy",
        "models/heroes_staging/kelvin_v2/kelvin",
        "models/heroes_wip/lash/lash",
        "models/heroes_staging/magician_v2/magician",
        "models/heroes_wip/mcginnis/mcginnis",
        "models/heroes_staging/mirage_v2/mirage",
        "models/heroes_staging/nano/nano_v2/nano",
        "models/heroes_wip/necro/necro",
        "models/heroes_wip/pocket/pocket",
        "models/heroes_wip/priest/priest",
        "models/heroes_wip/punkgoat/punkgoat",
        "models/heroes_staging/shiv/shiv",
        "models/heroes_wip/unicorn/unicorn",
        "models/heroes_wip/vampirebat/vampirebat",
        "models/heroes_staging/viper/viper",
        "models/heroes_staging/viscous/viscous",
        "models/heroes_staging/warden/warden",
        "models/heroes_wip/werewolf/werewolf",
        "models/heroes_wip/werewolf/transform/werewolf_transform",
        "models/heroes_wip/wraith/wraith",
        "models/heroes_staging/yamato_v2/yamato",
    };
    for (std::string_view p : kCurrentHeroPaths)
        if (view == p)
            return CharFilter::Heroes;

    // Legacy / unreleased / alternate hero body models.
    static constexpr std::string_view kLegacyHeroPaths[]{
        "models/heroes_staging/archer_v2/archer_v2",
        "models/heroes_wip/artist/artist",
        "models/heroes_staging/atlas_detective_v2/atlas_detective",
        "models/heroes_wip/baba/baba",
        "models/heroes_wip/chessmaster/chessmaster",
        "models/heroes_wip/deadpack/deadpack",
        "models/heroes_staging/engineer/engineer",
        "models/heroes_wip/frank/artsource/basebody/frank_basebody",
        "models/heroes_staging/gen_man/gen_man",
        "models/heroes_wip/gen_man/gen_man",
        "models/heroes_staging/ghost/ghost",
        "models/heroes_staging/inferno_v4/inferno",
        "models/heroes_staging/magician/magician",
        "models/heroes_wip/nurse/nurse",
        "models/heroes_staging/operative/operative",
        "models/heroes_staging/prof_dynamo/prof_dynamo",
        "models/heroes_wip/ratking/ratking",
        "models/heroes_staging/shiv_ult/shiv_ult",
        "models/heroes_staging/synth/synth",
        "models/heroes_staging/tengu/tengu_v2/tengu",
        "models/heroes_staging/viscous/viscous_inflated",
        "models/heroes_staging/wraith/wraith",
        "models/heroes_staging/wraith_gen_man/wraith_gen_man",
        "models/heroes_staging/wraith_magician/wraith_magician",
        "models/heroes_staging/wrecker/wrecker",
    };
    for (std::string_view p : kLegacyHeroPaths)
        if (view == p)
            return CharFilter::Legacy;

    // Hero weapons, pets, ability items, hats, projectiles & pickscreen props.
    static constexpr std::string_view kWeaponTokens[]{
        "gun", "weapon", "sword", "bow", "arrow", "hat", "bomb", "projectile", "turret",
        "pet", "owl", "pigeon", "feather", "effect", "pickscreen", "picker", "pillow",
        "helper", "stage", "bubble", "hourglass", "crane", "hand", "mortar", "crossbow",
        "statue", "prefab", "boulder", "swoosh", "ability", "dagger", "spray", "bat",
        "chain", "nail", "bell", "door", "trolley", "key", "dragon", "horse", "shield",
        "canister", "gravestone", "grave", "ampoule", "piece", "grenade", "armor", "knights",
        "boot", "scraps", "crow", "leaf", "bg", "wall", "roller", "nashala", "profanity",
    };
    for (std::string_view tok : kWeaponTokens)
        if (lo.find(tok) != std::string::npos)
            return CharFilter::Weapons;

    // Any other future/modded hero main body (e.g. models/heroes_wip/new_hero/new_hero.vmdl_c).
    if (slash != std::string_view::npos && slash > 0) {
        const std::size_t prev_slash = view.rfind('/', slash - 1);
        const std::string_view folder =
            prev_slash == std::string_view::npos ? view.substr(0, slash)
                                                 : view.substr(prev_slash + 1, slash - prev_slash - 1);
        if (stem == folder)
            return CharFilter::Heroes;
    }
    return CharFilter::Weapons;
}

std::string hero_codename(std::string_view model) {
    std::string lo = lower_ascii(model);
    for (char& ch : lo)
        if (ch == '\\')
            ch = '/';
    if (lo.rfind("models/dolly_stock/", 0) == 0)
        lo.erase(7, 12);
    static constexpr std::string_view kHeroPrefixes[]{"models/heroes/", "models/heroes_wip/",
                                                      "models/heroes_staging/"};
    bool hero_folder = false;
    for (const std::string_view prefix : kHeroPrefixes)
        if (lo.rfind(prefix, 0) == 0)
            hero_folder = true;
    if (!hero_folder || !character_model(lo))
        return {};
    const CharFilter kind = classify_character(lo);
    if (kind != CharFilter::Heroes && kind != CharFilter::Legacy)
        return {};
    std::string_view view(lo);
    if (view.size() > 7 && view.substr(view.size() - 7) == ".vmdl_c")
        view.remove_suffix(7);
    else if (view.size() > 5 && view.substr(view.size() - 5) == ".vmdl")
        view.remove_suffix(5);
    const std::size_t slash = view.rfind('/');
    return std::string(slash == std::string_view::npos ? view : view.substr(slash + 1));
}

std::vector<std::string_view> hero_search_aliases(std::string_view codename) {
    struct Alias {
        std::string_view codename;
        std::string_view aliases[2];
    };
    static constexpr Alias kAliases[]{
        {"abrams", {"atlas", {}}},      {"archer", {"orion", {}}},
        {"archer_v2", {"orion", {}}},   {"digger", {"krill", {}}},
        {"engineer", {"forge", {}}},    {"geist", {"ghost", {}}},
        {"ivy", {"tengu", {}}},         {"mcginnis", {"engineer", "forge"}},
        {"pocket", {"synth", {}}},
    };
    std::vector<std::string_view> out;
    if (codename.empty())
        return out;
    for (const auto& entry : kAliases)
        if (entry.codename == codename)
            for (const std::string_view alias : entry.aliases)
                if (!alias.empty())
                    out.push_back(alias);
    return out;
}

std::string tooltip_alias(const Row& row) {
    if (row.category != Category::Characters)
        return {};
    return tooltip_alias(row.name, row.model);
}

std::string tooltip_alias(std::string_view name, std::string_view model) {
    std::string codename = hero_codename(model);
    if (codename.empty())
        return {};
    std::string spelled = codename;
    for (char& ch : spelled)
        if (ch == '_')
            ch = ' ';
    if (lower_ascii(name).find(spelled) != std::string::npos)
        return {};
    return codename;
}

bool char_filter_matches(CharFilter filter, const Row& row) noexcept {
    if (row.category != Category::Characters)
        return false;
    switch (filter) {
    case CharFilter::All:
        return true;
    case CharFilter::Favorites:
        return row.favorite;
    case CharFilter::Modded:
        return !row.mod_pack.empty();
    case CharFilter::Heroes:
    case CharFilter::Legacy:
    case CharFilter::Weapons:
    case CharFilter::Npcs:
        return classify_character(row.model) == filter;
    default:
        return true;
    }
}

const char* light_label(std::uint32_t type) noexcept {
    return type < kLightTypeCount ? kLightLabels[type] : kLightLabels[0];
}

const char* light_type(std::uint32_t type) noexcept {
    return type < kLightTypeCount ? kLightTypes[type] : kLightTypes[0];
}

std::string light_thumb_relpath(std::uint32_t type) {
    std::string path = kLightThumbDir;
    path.push_back('/');
    path.append(light_type(type));
    path.append(".png");
    return path;
}

std::string lower_ascii(std::string_view text) {
    std::string lowered(text);
    for (char& ch : lowered)
        ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return lowered;
}

bool parse(std::string_view text, Catalog& out) {
    if (text.size() > kMaxIndexBytes)
        return false;
    // The Python writer never emits a BOM, but a hand-edited index may.
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);

    Catalog parsed;
    std::size_t position = 0;
    bool header = false;
    while (position < text.size()) {
        const std::size_t end = text.find('\n', position);
        std::string_view line = end == std::string_view::npos
                                    ? text.substr(position)
                                    : text.substr(position, end - position);
        position = end == std::string_view::npos ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        // A final newline ends the loop above; a blank line anywhere else is a
        // malformed row and rejects the whole index.
        if (line.empty())
            return false;
        if (!header) {
            if (!parse_header(line, parsed))
                return false;
            header = true;
        } else {
            if (parsed.rows.size() >= kMaxRows || parsed.rows.size() >= parsed.declared_count)
                return false;
            Row row;
            if (!parse_row(line, static_cast<std::uint32_t>(parsed.rows.size()), row))
                return false;
            parsed.rows.push_back(std::move(row));
        }
    }
    if (!header || parsed.declared_count != parsed.rows.size())
        return false;
    parsed.loaded = true;
    out = std::move(parsed);
    return true;
}

bool matches(const Row& row, std::string_view lowered) noexcept {
    for (std::size_t position = 0; position < lowered.size();) {
        while (position < lowered.size() &&
               std::isspace(static_cast<unsigned char>(lowered[position])))
            ++position;
        const std::size_t start = position;
        while (position < lowered.size() &&
               !std::isspace(static_cast<unsigned char>(lowered[position])))
            ++position;
        if (position > start && row.haystack.find(lowered.substr(start, position - start)) ==
                                    std::string::npos)
            return false;
    }
    return true;
}

void search(const Catalog& catalog, const Query& query, std::vector<std::uint32_t>& out,
            std::size_t limit) {
    out.clear();
    const std::string lowered = lower_ascii(query.text);
    out.reserve(limit ? std::min(limit, catalog.rows.size()) : catalog.rows.size());
    for (std::size_t index = 0; index < catalog.rows.size(); ++index) {
        const Row& row = catalog.rows[index];
        if (query.exclude_characters && row.category == Category::Characters)
            continue;
        if (!filter_matches(query.filter, row))
            continue;
        if (!lowered.empty() && !matches(row, lowered))
            continue;
        out.push_back(static_cast<std::uint32_t>(index));
        if (limit && out.size() >= limit)
            break;
    }
}

void search_characters(const Catalog& catalog, std::string_view text, CharFilter filter,
                       std::vector<std::uint32_t>& out, std::size_t limit) {
    out.clear();
    const std::string lowered = lower_ascii(text);
    out.reserve(limit ? std::min(limit, catalog.rows.size()) : 128u);
    for (std::size_t index = 0; index < catalog.rows.size(); ++index) {
        const Row& row = catalog.rows[index];
        if (!char_filter_matches(filter, row))
            continue;
        if (!lowered.empty() && !matches(row, lowered))
            continue;
        out.push_back(static_cast<std::uint32_t>(index));
        if (limit && out.size() >= limit)
            break;
    }
}

void Cache::reset() noexcept {
    cache_dir_.clear();
    catalog_.clear();
    ++generation_;
    stamp_size_ = 0;
    stamp_mtime_ = 0;
    have_stamp_ = false;
    next_check_ = 0;
    have_next_check_ = false;
    last_now_ = -1;
}

bool Cache::update(std::string_view cache_dir, double now) noexcept {
    if (!std::isfinite(now))
        now = 0;
    bool directory_changed = false;
    if (cache_dir != cache_dir_) {
        cache_dir_.assign(cache_dir);
        have_stamp_ = false;
        have_next_check_ = false;
        directory_changed = true;
    }
    if (cache_dir_.empty()) {
        if (catalog_.loaded) {
            catalog_.clear();
            ++generation_;
        }
        return false;
    }
    // A new ImGui context restarts GetTime; never wait a full second on it.
    if (have_next_check_ && now >= last_now_ && now < next_check_)
        return false;
    last_now_ = now;
    next_check_ = now + kCheckSeconds;
    have_next_check_ = true;

    std::error_code error;
    std::filesystem::path path;
    try {
        path = std::filesystem::u8path(cache_dir_) / std::filesystem::u8path(kIndexFile);
    } catch (...) {
        return false;
    }
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > kMaxIndexBytes) {
        if (catalog_.loaded) {
            catalog_.clear();
            ++generation_;
        }
        return false;
    }
    const auto write_time = std::filesystem::last_write_time(path, error);
    if (error) {
        if (catalog_.loaded) {
            catalog_.clear();
            ++generation_;
        }
        return false;
    }
    const std::int64_t mtime = std::int64_t(write_time.time_since_epoch().count());
    if (!directory_changed && have_stamp_ && stamp_size_ == size && stamp_mtime_ == mtime)
        return false;

    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (file.bad() || text.size() != size)
        return false;
    Catalog parsed;
    if (!parse(text, parsed))
        return false; // Keep the last good catalog; a half-written index is not a blank browser.
    parsed.cache_dir = cache_dir_;
    catalog_ = std::move(parsed);
    stamp_size_ = size;
    stamp_mtime_ = mtime;
    have_stamp_ = true;
    ++generation_;
    return true;
}

namespace poses {

std::vector<Entry> builtins() {
    std::vector<Entry> out;
    out.reserve(kBuiltinCount);
    for (std::size_t id = 0; id < kBuiltinCount; ++id)
        out.push_back(Entry{std::uint32_t(id), true, kBuiltinNames[id]});
    return out;
}

bool parse(std::string_view text, std::vector<Entry>& out) {
    if (text.size() > kMaxIndexBytes || text.find('\r') != std::string_view::npos ||
        text.find('\0') != std::string_view::npos)
        return false;
    // Every line ends in LF (the last one too).
    if (text.empty() || text.back() != '\n')
        return false;
    std::vector<std::string_view> lines;
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = text.find('\n', start);
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    auto split = [](std::string_view line, std::string_view (&fields)[3]) {
        const std::size_t a = line.find('\t');
        if (a == std::string_view::npos)
            return false;
        const std::size_t b = line.find('\t', a + 1);
        if (b == std::string_view::npos)
            return false;
        fields[0] = line.substr(0, a);
        fields[1] = line.substr(a + 1, b - a - 1);
        fields[2] = line.substr(b + 1);
        return fields[2].find('\t') == std::string_view::npos;
    };
    std::string_view header[3];
    std::uint32_t format = 0, count = 0;
    if (!split(lines[0], header) || header[0] != kMagic || !parse_u32(header[1], format) ||
        format != kFormat || !parse_u32(header[2], count) || count > kMaxRows ||
        lines.size() - 1 != count)
        return false;
    std::vector<Entry> parsed;
    parsed.reserve(count);
    for (std::size_t at = 1; at < lines.size(); ++at) {
        std::string_view fields[3];
        std::uint32_t id = 0;
        if (!split(lines[at], fields) || !parse_u32(fields[0], id) || id > kMaxId ||
            (fields[1] != "0" && fields[1] != "1") || fields[2].empty() ||
            fields[2].size() > kMaxNameBytes)
            return false;
        for (const auto& seen : parsed)
            if (seen.id == id)
                return false;
        parsed.push_back(Entry{id, fields[1] == "1", std::string(fields[2])});
    }
    out = std::move(parsed);
    return true;
}

#ifndef _WIN32
std::string default_dir() {
    if (const char* forced = std::getenv("DOLLY_POSE_LIBRARY_DIR"); forced && *forced)
        return forced;
    return {};
}
#endif

void PoseCache::force_check() noexcept {
    force_check_ = true;
}

void PoseCache::refresh_soon(double now) noexcept {
    force_check_ = true;
    burst_until_ = std::isfinite(now) ? now + kBurstWindowSeconds : kBurstWindowSeconds;
}

bool PoseCache::update(std::string_view dir, double now) noexcept {
    if (!std::isfinite(now))
        now = 0;
    bool directory_changed = false;
    if (!have_dir_ || dir != dir_) {
        try {
            dir_.assign(dir);
        } catch (...) {
            return false;
        }
        have_dir_ = true;
        have_stamp_ = false;
        directory_changed = true;
    }
    // A new ImGui context restarts GetTime; never wait a full second on it.
    if (!directory_changed && !force_check_ && now >= last_now_ && now < next_check_)
        return false;
    force_check_ = false;
    last_now_ = now;
    const double interval =
        (burst_until_ >= 0 && now <= burst_until_) ? kBurstCheckSeconds : kCheckSeconds;
    next_check_ = now + interval;
    if (burst_until_ >= 0 && now > burst_until_)
        burst_until_ = -1;
    auto fall_back = [&]() noexcept {
        have_stamp_ = false;
        if (!from_file_)
            return false;
        try {
            entries_ = builtins();
        } catch (...) {
            return false;
        }
        from_file_ = false;
        ++generation_;
        return true;
    };
    if (dir_.empty())
        return fall_back();
    std::error_code error;
    std::filesystem::path path;
    try {
        path = std::filesystem::u8path(dir_) / kIndexFile;
    } catch (...) {
        return fall_back();
    }
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > kMaxIndexBytes)
        return fall_back();
    const auto write_time = std::filesystem::last_write_time(path, error);
    if (error)
        return fall_back();
    const std::int64_t mtime = std::int64_t(write_time.time_since_epoch().count());
    if (have_stamp_ && stamp_size_ == size && stamp_mtime_ == mtime)
        return false;
    try {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return false;
        std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        if (file.bad() || text.size() != size)
            return false;
        std::vector<Entry> parsed;
        // A malformed index keeps the last good list (the built-ins at first).
        if (!parse(text, parsed))
            return directory_changed ? fall_back() : false;
        entries_ = std::move(parsed);
    } catch (...) {
        return false;
    }
    from_file_ = true;
    stamp_size_ = size;
    stamp_mtime_ = mtime;
    have_stamp_ = true;
    burst_until_ = -1;
    next_check_ = now + kCheckSeconds;
    ++generation_;
    return true;
}

} // namespace poses

namespace particles {
namespace {

std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> fields;
    for (std::size_t start = 0;;) {
        const std::size_t end = line.find('\t', start);
        if (end == std::string_view::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, end - start));
        start = end + 1;
    }
    return fields;
}

bool parse_i64(std::string_view text, std::int64_t& out) noexcept {
    if (text.empty() || text.front() == '+')
        return false;
    const char* first = text.data();
    const char* last = first + text.size();
    const auto result = std::from_chars(first, last, out);
    return result.ec == std::errc() && result.ptr == last;
}

char fold(char ch) noexcept {
    return char(std::tolower(static_cast<unsigned char>(ch)));
}

bool contains_folded(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty())
        return true;
    if (needle.size() > haystack.size())
        return false;
    for (std::size_t at = 0; at + needle.size() <= haystack.size(); ++at) {
        std::size_t i = 0;
        while (i < needle.size() && fold(haystack[at + i]) == needle[i])
            ++i;
        if (i == needle.size())
            return true;
    }
    return false;
}

} // namespace

namespace {

// Minimal RFC 3174 SHA-1 for deterministic particle thumbnail keys matching
// dolly/vpk_particle_thumbs.py (`hashlib.sha1(path.casefold()).hexdigest()[:16]`).
void sha1_hex16(std::string_view input, char out[17]) noexcept {
    std::uint32_t h0 = 0x67452301u;
    std::uint32_t h1 = 0xEFCDAB89u;
    std::uint32_t h2 = 0x98BADCFEu;
    std::uint32_t h3 = 0x10325476u;
    std::uint32_t h4 = 0xC3D2E1F0u;

    const std::uint64_t bit_len = std::uint64_t(input.size()) * 8u;
    const std::size_t padded_len = ((input.size() + 9u + 63u) / 64u) * 64u;
    std::vector<std::uint8_t> msg(padded_len, 0u);
    if (!input.empty())
        std::memcpy(msg.data(), input.data(), input.size());
    msg[input.size()] = 0x80u;
    for (int i = 0; i < 8; ++i)
        msg[padded_len - 1u - std::size_t(i)] = std::uint8_t((bit_len >> (i * 8)) & 0xFFu);

    auto rol = [](std::uint32_t v, unsigned n) noexcept {
        return (v << n) | (v >> (32u - n));
    };

    std::uint32_t w[80]{};
    for (std::size_t chunk = 0; chunk < padded_len; chunk += 64u) {
        for (int i = 0; i < 16; ++i) {
            const std::size_t o = chunk + std::size_t(i) * 4u;
            w[i] = (std::uint32_t(msg[o]) << 24) | (std::uint32_t(msg[o + 1]) << 16) |
                   (std::uint32_t(msg[o + 2]) << 8) | std::uint32_t(msg[o + 3]);
        }
        for (int i = 16; i < 80; ++i)
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);

        std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0, k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const std::uint32_t temp = rol(a, 5u) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30u);
            b = a;
            a = temp;
        }
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    const std::uint32_t words[2]{h0, h1};
    for (int wi = 0; wi < 2; ++wi)
        for (int nib = 0; nib < 8; ++nib)
            out[wi * 8 + nib] = kHex[(words[wi] >> ((7 - nib) * 4)) & 0xFu];
    out[16] = '\0';
}

}  // namespace

std::string thumb_relpath(std::string_view vpcf_path) {
    if (vpcf_path.empty())
        return {};
    std::string norm;
    norm.reserve(vpcf_path.size());
    for (char ch : vpcf_path) {
        if (ch == '\\')
            ch = '/';
        else if (ch >= 'A' && ch <= 'Z')
            ch = char(ch - 'A' + 'a');
        norm.push_back(ch);
    }
    if (norm.size() > 7 && norm.compare(norm.size() - 7, 7, ".vpcf_c") == 0)
        norm.resize(norm.size() - 2);
    char hex[17]{};
    sha1_hex16(norm, hex);
    std::string out = kParticleThumbDir;
    out.push_back('/');
    out.append(hex, 16);
    out.append(".png");
    return out;
}

bool parse(std::string_view text, ParticleCatalog& out) {
    if (text.empty() || text.size() > kMaxIndexBytes || text.back() != '\n' ||
        text.find('\r') != std::string_view::npos || text.find('\0') != std::string_view::npos)
        return false;
    std::vector<std::string_view> lines;
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = text.find('\n', start);
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    const auto header = split_tabs(lines[0]);
    std::uint32_t format = 0;
    std::uint64_t bytes = 0, count = 0;
    std::int64_t mtime = 0;
    if (header.size() != 6 || header[0] != kMagic || !parse_u32(header[1], format) ||
        format < kFormatMin || format > kFormat || !parse_u64(header[2], bytes) ||
        !parse_i64(header[3], mtime) ||
        !parse_u64(header[4], count) || count > kMaxRows || lines.size() - 1 != count ||
        header[5].empty())
        return false;
    ParticleCatalog parsed;
    parsed.vpk_bytes = bytes;
    parsed.vpk_mtime_ns = mtime;
    parsed.vpk.assign(header[5]);
    parsed.rows.reserve(std::size_t(count));
    for (std::size_t at = 1; at < lines.size(); ++at) {
        const auto fields = split_tabs(lines[at]);
        std::uint32_t id = 0;
        if (fields.size() != 5 || !parse_u32(fields[0], id) || id != at - 1 ||
            (fields[2] != "0" && fields[2] != "1") || fields[3].empty() ||
            fields[3].size() > kMaxNameBytes || fields[4].size() >= stage_fx::kPathBytes)
            return false;
        std::size_t category = kCategoryCount;
        for (std::size_t c = 0; c < kCategoryCount; ++c)
            if (fields[1] == kCategories[c])
                category = c;
        if (category == kCategoryCount)
            return false;
        ParticleRow row;
        row.id = id;
        row.category = std::uint8_t(category);
        row.favorite = fields[2] == "1";
        row.name.assign(fields[3]);
        row.path.assign(fields[4]);
        if (!stage_fx::valid_path(row.path.c_str()))
            return false;
        row.thumb = thumb_relpath(row.path);
        parsed.rows.push_back(std::move(row));
    }
    out = std::move(parsed);
    return true;
}

std::vector<std::uint32_t> filter(const ParticleCatalog& catalog, std::string_view query,
                                  std::size_t which) {
    std::vector<std::uint32_t> out;
    if (which >= kFilterCount)
        return out;
    std::vector<std::string> tokens;
    for (std::size_t at = 0; at < query.size();) {
        while (at < query.size() && std::isspace(static_cast<unsigned char>(query[at])))
            ++at;
        std::size_t end = at;
        while (end < query.size() && !std::isspace(static_cast<unsigned char>(query[end])))
            ++end;
        if (end > at) {
            std::string token(query.substr(at, end - at));
            for (char& ch : token)
                ch = fold(ch);
            tokens.push_back(std::move(token));
        }
        at = end;
    }
    for (const ParticleRow& row : catalog.rows) {
        if (which == 1 && !row.favorite)
            continue;
        if (which >= 2 && row.category != which - 2)
            continue;
        bool match = true;
        for (const auto& token : tokens)
            match = match && (contains_folded(row.name, token) || contains_folded(row.path, token));
        if (match)
            out.push_back(row.id);
    }
    return out;
}

#ifndef _WIN32
std::string default_dir() {
    if (const char* forced = std::getenv("DOLLY_PARTICLE_CATALOG_DIR"); forced && *forced)
        return forced;
    return {};
}
#endif

void ParticleCache::force_check() noexcept {
    force_check_ = true;
}

bool ParticleCache::update(std::string_view dir, double now) noexcept {
    if (!std::isfinite(now))
        now = 0;
    bool directory_changed = false;
    if (!have_dir_ || dir != dir_) {
        try {
            dir_.assign(dir);
        } catch (...) {
            return false;
        }
        have_dir_ = true;
        have_stamp_ = false;
        directory_changed = true;
    }
    // A new ImGui context restarts GetTime; never wait a full second on it.
    if (!directory_changed && !force_check_ && now >= last_now_ && now < next_check_)
        return false;
    force_check_ = false;
    last_now_ = now;
    next_check_ = now + kCheckSeconds;
    auto empty = [&]() noexcept {
        have_stamp_ = false;
        if (!loaded_)
            return false;
        catalog_ = ParticleCatalog{};
        loaded_ = false;
        ++generation_;
        return true;
    };
    if (dir_.empty())
        return empty();
    std::error_code error;
    std::filesystem::path path;
    try {
        path = std::filesystem::u8path(dir_) / kIndexFile;
    } catch (...) {
        return empty();
    }
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > kMaxIndexBytes)
        return empty();
    const auto write_time = std::filesystem::last_write_time(path, error);
    if (error)
        return empty();
    const std::int64_t mtime = std::int64_t(write_time.time_since_epoch().count());
    if (have_stamp_ && stamp_size_ == size && stamp_mtime_ == mtime)
        return false;
    try {
        std::ifstream file(path, std::ios::binary);
        if (!file)
            return false;
        std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        if (file.bad() || text.size() != size)
            return false;
        ParticleCatalog parsed;
        // A malformed index keeps the last good list.
        if (!parse(text, parsed))
            return directory_changed ? empty() : false;
        catalog_ = std::move(parsed);
    } catch (...) {
        return false;
    }
    loaded_ = true;
    stamp_size_ = size;
    stamp_mtime_ = mtime;
    have_stamp_ = true;
    ++generation_;
    return true;
}

} // namespace particles

} // namespace dolly::sandbox_catalog
