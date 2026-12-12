// Scene sandbox stock model catalog: the DLYVMIDX parser, multi-token search,
// category/Favorites filters and the throttled reload cache. On Windows the
// same executable also proves the lazy DX11 thumbnail cache (WARP, generated
// PNG) loads, stays bounded and releases every SRV with the device.
#include "dolly_sandbox_catalog.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#endif

using namespace dolly::sandbox_catalog;

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

std::string thumb_for(unsigned index) {
    constexpr char hex[] = "0123456789abcdef";
    std::string text = "thumbs/";
    for (int digit = 0; digit < 15; ++digit)
        text.push_back(hex[(index + digit) % 16]);
    text.push_back(hex[index % 16]);
    text += ".png";
    return text;
}

std::string header(std::uint32_t count) {
    return "DLYVMIDX\t2\t4096\t1700000000000000000\t" + std::to_string(count) +
           "\tC:/game/citadel/pak01_dir.vpk\n";
}

std::string row(unsigned index, const char* category, bool favorite, const char* name,
                const char* model) {
    return std::to_string(index) + "\t" + category + "\t" + (favorite ? "1" : "0") + "\t" + name +
           "\t" + model + "\t" + thumb_for(index) + "\n";
}

std::string sample_index() {
    std::string text = header(5);
    text += row(0, "Street", true, "Citi Crate 01",
                "models/props_street/citi_crate_01.vmdl_c");
    text += row(1, "Props", false, "Gold Crate", "models/props_gameplay/gold_crate.vmdl_c");
    text += row(2, "Architecture", false, "Arch Bench",
                "models/architecture/arch_gov/chair_bank_01.vmdl_c");
    text += row(3, "Vehicles", true, "Car 01", "models/props_vehicles/car_01.vmdl_c");
    text += row(4, "Misc", false, "Oddity", "models/misc/oddity.vmdl_c");
    return text;
}

Catalog parse_or_throw(std::string_view text) {
    Catalog catalog;
    if (!parse(text, catalog))
        throw std::runtime_error("fixture index did not parse");
    return catalog;
}

void test_parse_and_search() {
    Catalog catalog = parse_or_throw(sample_index());
    require(catalog.loaded, "catalog is not marked loaded");
    require(catalog.rows.size() == 5, "catalog lost rows");
    require(catalog.declared_count == 5, "declared count differs");
    require(catalog.vpk_bytes == 4096 && catalog.vpk_mtime_ns == 1700000000000000000ull,
            "header fingerprint differs");
    require(catalog.rows[0].id == 0 && catalog.rows[0].category == Category::Street &&
                catalog.rows[0].favorite && catalog.rows[0].name == "Citi Crate 01",
            "row 0 differs");
    require(catalog.rows[0].thumb == thumb_for(0), "thumb relpath differs");
    require(catalog.rows[2].category == Category::Architecture, "category mapping differs");
    Category category = Category::Misc;
    require(parse_category("Foliage", category) && category == Category::Foliage,
            "Foliage is not a category");
    require(!parse_category("foliage", category) && !parse_category("Bogus", category),
            "category parsing is not exact");

    // Multi-token search is case-insensitive and spans name + model path.
    std::vector<std::uint32_t> found;
    Query query;
    query.text = "STREET crate";
    search(catalog, query, found);
    require(found.size() == 1 && found[0] == 0, "multi-token search failed");
    query.text = "crate";
    search(catalog, query, found);
    require(found.size() == 2, "single-token search failed");
    query.text = "car";
    search(catalog, query, found);
    require(found.size() == 1 && found[0] == 3, "search did not scan the model path");
    query.text = "models/architecture";
    search(catalog, query, found);
    require(found.size() == 1 && found[0] == 2, "path search failed");
    query.text = "no such model";
    search(catalog, query, found);
    require(found.empty(), "absent tokens matched");
    query.text.clear();
    search(catalog, query, found);
    require(found.size() == 5, "empty search lost rows");

    // Category and Favorites filters, alone and combined with text.
    query.filter = Filter::Favorites;
    search(catalog, query, found);
    require(found.size() == 2 && found[0] == 0 && found[1] == 3, "Favorites filter failed");
    query.filter = Filter::Props;
    search(catalog, query, found);
    require(found.size() == 1 && found[0] == 1, "Props filter failed");
    query.filter = Filter::Street;
    query.text = "gold";
    search(catalog, query, found);
    require(found.empty(), "search ignored the category filter");
    query.text.clear();
    query.filter = Filter::Misc;
    search(catalog, query, found);
    require(found.size() == 1 && found[0] == 4, "Misc filter failed");

    require(std::strcmp(light_label(1), "Spot") == 0 &&
                std::strcmp(light_type(4), "barn") == 0 &&
                light_thumb_relpath(1) == "thumbs/lights/spot.png",
            "light tile naming differs");
    // A format-1 index from an older cache still parses row for row; the
    // desktop rebuilds it on the next open. Only the row layout matters here.
    std::string legacy = sample_index();
    const std::size_t format_at = legacy.find("DLYVMIDX\t2\t");
    require(format_at != std::string::npos, "fixture format field missing");
    legacy[format_at + 9] = '1';
    Catalog legacy_catalog = parse_or_throw(legacy);
    require(legacy_catalog.rows.size() == 5 && legacy_catalog.rows[0].name == "Citi Crate 01",
            "format-1 index did not stay readable");
    std::printf("Sandbox catalog: header, rows, multi-token search and filters passed.\n");
}

void test_hero_names_and_aliases() {
    // Format 4 (dolly/vpk_models.py CACHE_FORMAT) names hero bodies with their
    // official names; the codename stays searchable through the model path.
    static_assert(kFormatMin == 1 && kFormatMax == 4, "catalog format window");
    std::string text = "DLYVMIDX\t4\t4096\t1700000000000000000\t9\tC:/game/citadel/pak01_dir.vpk\n";
    text += row(0, "Characters", false, "Holliday", "models/heroes_staging/astro/astro.vmdl_c");
    text += row(1, "Characters", false, "Seven",
                "models/heroes_staging/gigawatt_prisoner/gigawatt_prisoner.vmdl_c");
    text += row(2, "Characters", false, "Grey Talon", "models/heroes_staging/archer/archer.vmdl_c");
    text += row(3, "Characters", false, "Paige", "models/heroes_wip/bookworm/bookworm.vmdl_c");
    text += row(4, "Characters", false, "Celeste", "models/heroes_wip/unicorn/unicorn.vmdl_c");
    text += row(5, "Characters", false, "Haze", "models/heroes_staging/haze/haze.vmdl_c");
    text += row(6, "Characters", false, "Holliday (Stock)",
                "models/dolly_stock/heroes_staging/astro/astro.vmdl_c");
    text += row(7, "Characters", false, "Astro Gun",
                "models/heroes_staging/astro/astro_gun.vmdl_c");
    text += row(8, "Props", false, "Astro", "models/props_misc/astro.vmdl_c");
    Catalog catalog = parse_or_throw(text);
    require(catalog.rows.size() == 9, "format-4 hero index did not parse");
    std::vector<std::uint32_t> found;
    auto finds = [&](const char* q, std::uint32_t id) {
        search_characters(catalog, q, CharFilter::All, found);
        for (const auto value : found)
            if (value == id)
                return true;
        return false;
    };
    require(finds("holliday", 0) && finds("astro", 0) && finds("HOLLIDAY", 6),
            "Holliday / astro search failed");
    require(finds("seven", 1) && finds("gigawatt", 1), "Seven / gigawatt search failed");
    require(finds("grey talon", 2) && finds("archer", 2) && finds("orion", 2),
            "Grey Talon / archer / orion search failed");
    require(finds("paige", 3) && finds("bookworm", 3), "Paige / bookworm search failed");
    require(finds("celeste", 4) && finds("unicorn", 4), "Celeste / unicorn search failed");
    require(!finds("orion", 0) && !finds("orion", 5), "a search alias leaked to other heroes");
    // Codenames come only from hero bodies.
    require(hero_codename("models/heroes_staging/astro/astro.vmdl_c") == "astro" &&
                hero_codename("models/dolly_stock/heroes_staging/astro/astro.vmdl_c") == "astro" &&
                hero_codename("models/heroes_wip/werewolf/transform/werewolf_transform.vmdl_c") ==
                    "werewolf_transform" &&
                hero_codename("models/heroes_staging/archer_v2/archer_v2.vmdl_c") == "archer_v2",
            "hero codename differs");
    require(hero_codename("models/heroes_staging/astro/astro_gun.vmdl_c").empty() &&
                hero_codename("models/props_misc/astro.vmdl_c").empty() &&
                hero_codename("models/npc/trooper/trooper.vmdl_c").empty() &&
                hero_codename(
                    "models/heroes_wip/familiar/helper/familiar_helper_hero_select.vmdl_c")
                    .empty(),
            "a non-hero model produced a codename");
    // Tooltip alias: only when the clean label does not already spell it.
    require(tooltip_alias(catalog.rows[0]) == "astro" &&
                tooltip_alias(catalog.rows[1]) == "gigawatt_prisoner" &&
                tooltip_alias(catalog.rows[6]) == "astro",
            "tooltip alias missing for a renamed hero");
    require(tooltip_alias(catalog.rows[5]).empty() && tooltip_alias(catalog.rows[7]).empty() &&
                tooltip_alias(catalog.rows[8]).empty(),
            "tooltip alias shown for a matching name or a non-hero");
    require(tooltip_alias("Gen Man", "models/heroes_staging/gen_man/gen_man.vmdl_c").empty(),
            "a path-derived hero label showed its own codename");
    const auto mcginnis = hero_search_aliases("mcginnis");
    require(mcginnis.size() == 2 && mcginnis[0] == "engineer" && mcginnis[1] == "forge" &&
                hero_search_aliases("astro").empty() && hero_search_aliases("").empty(),
            "hero search aliases differ");
    // Formats 1..4 parse; 5 is from a newer build.
    std::string newer = text;
    newer[9] = '5';
    Catalog keep = catalog;
    require(!parse(newer, keep) && keep.rows.size() == 9, "format 5 index accepted");
    std::string older = text;
    older[9] = '3';
    require(parse(older, keep), "format 3 index rejected");
    std::printf("Sandbox catalog: hero names, codename search and tooltip aliases passed.\n");
}

void expect_rejected(std::string_view text, const char* message) {
    Catalog catalog = parse_or_throw(sample_index());
    const std::string keep = catalog.rows[0].name;
    require(!parse(text, catalog), message);
    require(catalog.rows.size() == 5 && catalog.rows[0].name == keep,
            "a rejected index changed the previous catalog");
}

void test_rejections() {
    expect_rejected("", "empty index accepted");
    expect_rejected("NOTMAGIC\t1\t1\t2\t1\tC:/x.vpk\n", "bad magic accepted");
    expect_rejected("DLYVMIDX\t5\t1\t2\t1\tC:/x.vpk\n", "bad format accepted");
    expect_rejected("DLYVMIDX\t0\t1\t2\t1\tC:/x.vpk\n", "format zero accepted");
    expect_rejected("DLYVMIDX\t1\t1\t2\t1\n", "five-column header accepted");
    expect_rejected("DLYVMIDX\t1\t1\t2\t1\tC:/x.vpk\textra\n", "seven-column header accepted");
    expect_rejected("DLYVMIDX\t1\tx\t2\t1\tC:/x.vpk\n", "non-numeric size accepted");
    expect_rejected(header(1) + "1\tProps\t0\tName\tmodels/a.vmdl_c\t" + thumb_for(0) + "\n",
                    "non-sequential id accepted");
    expect_rejected(header(1) + "0\tBogus\t0\tName\tmodels/a.vmdl_c\t" + thumb_for(0) + "\n",
                    "unknown category accepted");
    expect_rejected(header(1) + "0\tProps\t2\tName\tmodels/a.vmdl_c\t" + thumb_for(0) + "\n",
                    "favorite 2 accepted");
    expect_rejected(header(1) + "0\tProps\t0\t\tmodels/a.vmdl_c\t" + thumb_for(0) + "\n",
                    "empty display name accepted");
    expect_rejected(header(1) + "0\tProps\t0\tName\tmodels/a.vmdl_c\n",
                    "missing column accepted");
    expect_rejected(header(1) + "0\tProps\t0\tName\tmodels\\a.vmdl_c\t" + thumb_for(0) + "\n",
                    "backslash model accepted");
    expect_rejected(header(1) + "0\tProps\t0\tName\tmodels/../a.vmdl_c\t" + thumb_for(0) + "\n",
                    "parent component accepted");
    expect_rejected(header(1) + "0\tProps\t0\tName\tmodels/a.vmdl\t" + thumb_for(0) + "\n",
                    "uncompiled model accepted");
    expect_rejected(header(1) + "0\tProps\t0\tName\tprops/a.vmdl_c\t" + thumb_for(0) + "\n",
                    "model outside models/ accepted");
    expect_rejected(header(1) + "0\tProps\t0\tName\tmodels/a.vmdl_c\tthumbs/xyz.png\n",
                    "malformed thumb accepted");
    expect_rejected(header(1) + "0\tProps\t0\tName\tmodels/a.vmdl_c\t" + thumb_for(0) +
                        "\tpack\textra\n",
                    "eight-column row accepted");
    Catalog modded = parse_or_throw(header(1) + "0\tCharacters\t0\tFamiliar Wip\t"
                                    "models/heroes_wip/familiar/familiar_wip.vmdl_c\t" +
                                    thumb_for(0) + "\trem_chrome_hearts\n");
    require(modded.rows[0].mod_pack == "rem_chrome_hearts", "optional mod_pack column parsed");
    require(char_filter_matches(CharFilter::Modded, modded.rows[0]),
            "Modded character filter matches modded row");
    expect_rejected(header(2) + row(0, "Props", false, "A", "models/a.vmdl_c"),
                    "row count mismatch accepted");
    expect_rejected(header(1) + "\n" + row(0, "Props", false, "A", "models/a.vmdl_c"),
                    "interior blank line accepted");
    // UTF-8 display names are legal; control bytes are not.
    Catalog utf8 = parse_or_throw(header(1) + row(0, "Props", false, "Caf\xC3\xA9", "models/a.vmdl_c"));
    require(utf8.rows[0].name == "Caf\xC3\xA9", "UTF-8 display name rejected");
    expect_rejected(header(1) + row(0, "Props", false, "Bad\x01name", "models/a.vmdl_c"),
                    "control byte accepted");
    std::printf("Sandbox catalog: malformed headers and rows are rejected strictly.\n");
}

std::filesystem::path temp_directory(const char* leaf) {
    std::error_code error;
    const auto root = std::filesystem::temp_directory_path(error);
    require(!error, "temporary directory unavailable");
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = root / (std::string("DollySandboxCatalog-") + std::to_string(stamp) +
                                   "-" + leaf);
    std::filesystem::remove_all(directory, error);
    require(std::filesystem::create_directories(directory, error) && !error,
            "cannot create the sandbox catalog fixture directory");
    return directory;
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    require(bool(file), "cannot open the catalog fixture for writing");
    file.write(text.data(), std::streamsize(text.size()));
    require(bool(file), "cannot write the catalog fixture");
}

// Pose Library index (dolly/pose_library.py poses.idx): strict parse, the
// built-in fallback and the throttled reload.
void test_pose_index() {
    namespace pl = poses;
    const auto builtin = pl::builtins();
    require(builtin.size() == 6 && builtin[0].name == "Heroic Stance" &&
                builtin[5].name == "Arms Crossed" && builtin[5].id == 5 && builtin[3].builtin,
            "pose built-ins are wrong");
    const std::string good = "DLYPLIB1\t1\t3\n0\t1\tHeroic Stance\n1\t1\tAction Sprint\n"
                             "100\t0\tHaze Pose 1\n";
    std::vector<pl::Entry> rows;
    require(pl::parse(good, rows) && rows.size() == 3 && rows[2].id == 100 &&
                !rows[2].builtin && rows[2].name == "Haze Pose 1" && rows[1].builtin,
            "a good pose index did not parse");
    const std::string bad[] = {
        "",
        "DLYPLIB1\t1\t0",                                        // no final LF
        "DLYPLIB2\t1\t0\n",                                      // magic
        "DLYPLIB1\t2\t0\n",                                      // format
        "DLYPLIB1\t1\t2\n0\t1\tA\n",                             // count mismatch
        "DLYPLIB1\t1\t1\n0\t2\tA\n",                             // builtin flag
        "DLYPLIB1\t1\t1\n0\t1\t\n",                              // empty name
        "DLYPLIB1\t1\t1\n70000\t0\tA\n",                         // id past 65535
        "DLYPLIB1\t1\t2\n100\t0\tA\n100\t0\tB\n",                // repeated id
        "DLYPLIB1\t1\t1\r\n0\t1\tA\r\n",                         // CRLF
        "DLYPLIB1\t1\t1\n0\t1\tA\tB\n",                          // a tab in the name
        "DLYPLIB1\t1\t1\n-1\t1\tA\n",                            // signed id
        "DLYPLIB1\t1\t1\n0\t1\t" + std::string(256, 'x') + "\n", // oversized name
    };
    for (const auto& text : bad) {
        std::vector<pl::Entry> kept = builtin;
        require(!pl::parse(text, kept) && kept.size() == 6,
                "a malformed pose index parsed or touched its output");
    }
    std::vector<pl::Entry> empty;
    require(pl::parse("DLYPLIB1\t1\t0\n", empty) && empty.empty(), "an empty index failed");

    const auto dir = temp_directory("poses");
    pl::PoseCache cache;
    require(cache.entries().size() == 6 && !cache.from_file(), "a new cache is not the built-ins");
    require(!cache.update(dir.u8string(), 0.0) && cache.entries().size() == 6 &&
                !cache.from_file(),
            "a missing index did not keep the built-ins");
    write_text(dir / pl::kIndexFile, good);
    require(!cache.update(dir.u8string(), 0.5), "the throttled check reloaded");
    require(cache.update(dir.u8string(), 1.1) && cache.from_file() && cache.entries().size() == 3,
            "a new index did not load after the throttle");
    write_text(dir / pl::kIndexFile, "DLYPLIB1\tbroken\n");
    require(!cache.update(dir.u8string(), 2.2) && cache.entries().size() == 3,
            "a malformed rewrite dropped the last good list");
    std::error_code error;
    std::filesystem::remove(dir / pl::kIndexFile, error);
    require(cache.update(dir.u8string(), 3.3) && !cache.from_file() &&
                cache.entries().size() == 6,
            "a removed index did not fall back to the built-ins");
    // A directory change loads at once, even inside the throttle window.
    const auto other = temp_directory("poses-other");
    write_text(other / pl::kIndexFile, good);
    require(cache.update(other.u8string(), 3.4) && cache.entries().size() == 3,
            "a directory change did not reload at once");
    // refresh_soon burst-polls every 50 ms after a save/delete so updates appear right away.
    const std::string updated = "DLYPLIB1\t1\t4\n0\t1\tHeroic Stance\n1\t1\tAction Sprint\n"
                                "100\t0\tHaze Pose 1\n101\t0\tHaze Pose 2\n";
    cache.refresh_soon(3.5);
    require(!cache.update(other.u8string(), 3.5), "unchanged index reloaded on burst start");
    write_text(other / pl::kIndexFile, updated);
    require(cache.update(other.u8string(), 3.56) && cache.entries().size() == 4,
            "refresh_soon did not reload within the 50 ms burst window");
    // force_check forces an immediate stat on popup re-open.
    write_text(other / pl::kIndexFile, good);
    require(!cache.update(other.u8string(), 3.7), "steady throttle did not resume after burst");
    cache.force_check();
    require(cache.update(other.u8string(), 3.7) && cache.entries().size() == 3,
            "force_check did not bypass the 1 s throttle");
#ifdef _WIN32
    SetEnvironmentVariableA("DOLLY_POSE_LIBRARY_DIR", other.u8string().c_str());
    require(pl::default_dir() == other.u8string(), "DOLLY_POSE_LIBRARY_DIR is ignored");
    SetEnvironmentVariableA("DOLLY_POSE_LIBRARY_DIR", nullptr);
    const std::string fallback = pl::default_dir();
    const std::string suffix = "\\DeadlockDolly\\pose_library";
    require(fallback.size() > suffix.size() &&
                fallback.compare(fallback.size() - suffix.size(), suffix.size(), suffix) == 0,
            "the default pose library folder is not under LOCALAPPDATA");
#endif
    std::filesystem::remove_all(dir, error);
    std::filesystem::remove_all(other, error);
    std::puts("Sandbox catalog: pose library index parse, fallback and reload passed.");
}

void test_cache_reload() {
    const auto first = temp_directory("first");
    const auto second = temp_directory("second");
    std::error_code error;
    write_text(first / kIndexFile, sample_index());
    std::string shorter = header(1) + row(0, "Props", true, "Only", "models/only.vmdl_c");
    write_text(second / kIndexFile, shorter);

    Cache cache;
    require(!cache.update("", 0.0) && !cache.loaded(), "an empty cache dir loaded something");
    require(cache.update(first.u8string(), 0.0) && cache.loaded(),
            "the first index did not load");
    require(cache.catalog().rows.size() == 5, "first index lost rows");
    require(cache.generation() == 1, "first load did not bump the generation");
    require(!cache.update(first.u8string(), 0.1), "the throttled check reloaded");
    require(!cache.update(first.u8string(), 0.9), "the second throttle window reloaded");

    // Rewrite only the first index; the size change invalidates the stamp.
    write_text(first / kIndexFile, shorter);
    require(cache.update(first.u8string(), 1.1) && cache.catalog().rows.size() == 1,
            "a changed index did not reload");
    require(cache.generation() == 2, "reload did not bump the generation");

    // A different directory reloads immediately, even inside the throttle.
    require(cache.update(second.u8string(), 1.2) && cache.catalog().rows.size() == 1,
            "a cache directory change did not reload");

    // A same-size rewrite is detected through the modification time alone.
    const std::string same_size = header(1) + row(0, "Props", true, "Onlx", "models/only.vmdl_c");
    require(same_size.size() == shorter.size(), "the same-size fixture differs in length");
    write_text(second / kIndexFile, same_size);
    std::filesystem::last_write_time(
        second / kIndexFile,
        std::filesystem::last_write_time(second / kIndexFile, error) + std::chrono::seconds(1),
        error);
    require(!error, "cannot bump the index modification time");
    require(cache.update(second.u8string(), 2.3) && cache.catalog().rows[0].name == "Onlx",
            "an mtime-only index change did not reload");

    // A malformed rewrite keeps the last good catalog.
    write_text(second / kIndexFile, "DLYVMIDX\tbad\n");
    require(!cache.update(second.u8string(), 3.4), "a malformed index was accepted");
    require(cache.loaded() && cache.catalog().rows.size() == 1,
            "a malformed index blanked the previous catalog");

    // A missing index is not a fatal state.
    std::filesystem::remove(second / kIndexFile);
    require(!cache.update(second.u8string(), 4.6), "a missing index was reported as loaded");
    require(!cache.loaded(), "a missing index kept a stale catalog");

    std::filesystem::remove_all(first, error);
    std::filesystem::remove_all(second, error);
    std::printf("Sandbox catalog: throttled reload, directory change, stale and missing files "
                "passed.\n");
}

#ifdef _WIN32
// A 16x16 RGBA PNG generated for this test only (gradient, no game asset).
const unsigned char kPng[] = {
    137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 16, 0, 0, 0, 16, 8, 6,
    0, 0, 0, 31, 243, 255, 97, 0, 0, 1, 39, 73, 68, 65, 84, 120, 218, 21, 204, 193, 128, 69,
    33, 0, 0, 192, 135, 240, 17, 66, 8, 33, 132, 16, 66, 8, 33, 132, 16, 66, 8, 33, 132, 16, 66,
    200, 96, 119, 58, 204, 117, 190, 239, 203, 127, 63, 2, 145, 68, 166, 80, 105, 116, 6, 147,
    197, 230, 112, 249, 190, 159, 128, 64, 36, 145, 41, 84, 26, 157, 193, 100, 177, 57, 220, 223,
    11, 130, 128, 64, 36, 145, 41, 84, 26, 157, 193, 100, 177, 57, 220, 240, 130, 40, 32, 16, 73,
    100, 10, 149, 70, 103, 48, 89, 108, 14, 55, 190, 32, 9, 8, 68, 18, 153, 66, 165, 209, 25, 76,
    22, 155, 195, 77, 47, 200, 2, 2, 145, 68, 166, 80, 105, 116, 6, 147, 197, 230, 112, 243, 11,
    138, 128, 64, 36, 145, 41, 84, 26, 157, 193, 100, 177, 57, 220, 242, 130, 42, 32, 16, 73, 100,
    10, 149, 70, 103, 48, 89, 108, 14, 183, 190, 160, 9, 8, 68, 18, 153, 66, 165, 209, 25, 76, 22,
    155, 195, 109, 47, 232, 2, 2, 145, 68, 166, 80, 105, 116, 6, 147, 197, 230, 112, 251, 11, 134,
    128, 64, 36, 145, 41, 84, 26, 157, 193, 100, 177, 57, 220, 241, 130, 41, 32, 16, 73, 100, 10,
    149, 70, 103, 48, 89, 108, 14, 119, 190, 96, 9, 8, 68, 18, 153, 66, 165, 209, 25, 76, 22, 155,
    195, 93, 47, 216, 2, 2, 145, 68, 166, 80, 105, 116, 6, 147, 197, 230, 112, 247, 11, 142, 128,
    64, 36, 145, 41, 84, 26, 157, 193, 100, 177, 57, 220, 243, 130, 43, 32, 16, 73, 100, 10, 149,
    70, 103, 48, 89, 108, 14, 151, 127, 224, 141, 63, 31, 74, 14, 248, 111, 0, 0, 0, 0, 73, 69,
    78, 68, 174, 66, 96, 130};

void write_png(const std::filesystem::path& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        char message[512];
        std::snprintf(message, sizeof(message),
                      "cannot create the thumbnail fixture %s (error %lu)",
                      path.u8string().c_str(), GetLastError());
        throw std::runtime_error(message);
    }
    DWORD written = 0;
    const bool okay = WriteFile(file, kPng, DWORD(sizeof(kPng)), &written, nullptr) &&
                      written == sizeof(kPng);
    CloseHandle(file);
    require(okay, "cannot write the thumbnail fixture");
}

void test_texture_cache() {
    const auto directory = temp_directory("thumbs");
    std::error_code error;
    std::filesystem::create_directories(directory / "thumbs", error);
    write_png(directory / "thumbs" / "0123456789abcdef.png");
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL level{};
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, &level, &context)),
            "WARP device creation failed");
    textures::attach(device);
    require(textures::find(directory.u8string(), "thumbs/missing.png") == nullptr,
            "a missing PNG produced a texture");
    require(textures::request_missing(directory.u8string(), "thumbs/missing.png"),
            "the first missing request was suppressed");
    require(!textures::request_missing(directory.u8string(), "thumbs/missing.png"),
            "a missing request was not deduplicated");
    ID3D11ShaderResourceView* view =
        textures::find(directory.u8string(), "thumbs/0123456789abcdef.png");
    require(view != nullptr, "the PNG did not load");
    require(textures::find(directory.u8string(), "thumbs/0123456789abcdef.png") == view,
            "the texture cache did not return the same SRV");
    require(textures::stats().loads == 1 && textures::stats().entries == 1,
            "texture stats differ");

    // Newly generated thumbnails appear after the bounded presence check.
    write_png(directory / "thumbs" / "missing.png");
    std::this_thread::sleep_for(std::chrono::milliseconds(1600));
    require(textures::find(directory.u8string(), "thumbs/missing.png") != nullptr,
            "a thumbnail generated later did not appear");

    // Bounded LRU: 130 distinct files leave at most 128 SRVs alive.
    for (unsigned index = 0; index < 130; ++index) {
        char file_name[24];
        std::snprintf(file_name, sizeof(file_name), "t%03u.png", index);
        write_png(directory / "thumbs" / file_name);
        char relative[40];
        std::snprintf(relative, sizeof(relative), "thumbs/%s", file_name);
        require(textures::find(directory.u8string(), relative) != nullptr,
                "an LRU fixture thumbnail failed to load");
    }
    const auto stats = textures::stats();
    require(stats.entries <= std::uint32_t(textures::kMaxTextures),
            "the texture cache exceeded its bound");
    require(stats.loads >= 131 && stats.evictions >= 2, "the LRU did not evict");
    textures::release_device_resources();
    require(textures::stats().entries == 0, "release left a thumbnail SRV");
    require(textures::find(directory.u8string(), "thumbs/0123456789abcdef.png") == nullptr,
            "a released cache still returned a texture");
    context->ClearState();
    context->Release();
    device->Release();
    std::filesystem::remove_all(directory, error);
    std::printf("Sandbox catalog: WARP PNG load, dedup, late thumbnail and 128-SRV LRU passed.\n");
}
#endif
} // namespace

void test_particle_index() {
    namespace px = particles;
    const std::string head = "DLYVPIDX\t1\t4096\t1700000000000000000\t";
    const std::string tail = "\tC:/game/citadel/pak01_dir.vpk\n";
    const std::string good =
        head + "4" + tail +
        "0\tAbilities\t1\tDynamo Singularity\tparticles/abilities/dynamo/dynamo_singularity.vpcf\n"
        "1\tWeapons\t0\tTracer Heavy\tparticles/weapons/tracer_heavy.vpcf\n"
        "2\tEnvironment\t1\tFire Large\tparticles/world/fire/fire_large.vpcf\n"
        "3\tNPC\t0\tTrooper Spawn\tparticles/npc/trooper/trooper_spawn.vpcf\n";
    px::ParticleCatalog catalog;
    require(px::parse(good, catalog) && catalog.rows.size() == 4 && catalog.vpk_bytes == 4096 &&
                catalog.vpk == "C:/game/citadel/pak01_dir.vpk" && catalog.rows[2].favorite &&
                catalog.rows[2].category == 2 && catalog.rows[3].name == "Trooper Spawn",
            "a good particle index did not parse");
    auto ids = [&](std::string_view query, std::size_t which) {
        return px::filter(catalog, query, which);
    };
    require(ids("", 0).size() == 4, "All lists every row");
    require(ids("", 1) == std::vector<std::uint32_t>{0, 2}, "Favorites");
    require(ids("", 2) == std::vector<std::uint32_t>{0} && ids("", 6) == std::vector<std::uint32_t>{3},
            "a category pill");
    require(ids("FIRE  large", 0) == std::vector<std::uint32_t>{2}, "tokens, case-insensitive");
    require(ids("world", 0) == std::vector<std::uint32_t>{2}, "the path matches too");
    require(ids("fire", 2).empty() && ids("", 7).empty(), "pill and token combine");
    const std::string row0 = "0\tItems\t0\tA\tparticles/a.vpcf\n";
    const std::string bad[] = {
        "",
        head + "0" + tail.substr(0, tail.size() - 1),                     // no final LF
        "DLYVPIDY\t1\t1\t1\t0" + tail,                                     // magic
        "DLYVPIDX\t3\t1\t1\t0" + tail,                                     // format
        "DLYVPIDX\t1\t1\t1\t0\t\n",                                        // empty vpk
        head + "2" + tail + row0,                                          // count mismatch
        head + "1" + tail + "1\tItems\t0\tA\tparticles/a.vpcf\n",          // id out of order
        head + "1" + tail + "0\tProps\t0\tA\tparticles/a.vpcf\n",          // category
        head + "1" + tail + "0\tItems\t2\tA\tparticles/a.vpcf\n",          // favorite flag
        head + "1" + tail + "0\tItems\t0\t\tparticles/a.vpcf\n",           // empty name
        head + "1" + tail + "0\tItems\t0\tA\tmodels/a.vmdl\n",             // not an effect
        head + "1" + tail + "0\tItems\t0\tA\tparticles/../a.vpcf\n",       // traversal
        head + "1" + tail + "0\tItems\t0\tA\tparticles/a.vpcf\textra\n",   // extra field
        head + "1\tC:/x.vpk\r\n" + "0\tItems\t0\tA\tparticles/a.vpcf\r\n", // CRLF
        head + "1" + tail + "0\tItems\t0\tA\tparticles/" + std::string(180, 'a') + ".vpcf\n",
    };
    for (const auto& text : bad) {
        px::ParticleCatalog kept = catalog;
        require(!px::parse(text, kept) && kept.rows.size() == 4,
                "a malformed particle index parsed or touched its output");
    }
    px::ParticleCatalog empty;
    require(px::parse(head + "0" + tail, empty) && empty.rows.empty(), "an empty index failed");

    const auto dir = temp_directory("particles");
    px::ParticleCache cache;
    require(!cache.loaded() && cache.catalog().rows.empty(), "a new cache is not empty");
    require(!cache.update(dir.u8string(), 0.0) && !cache.loaded(), "a missing index loaded");
    write_text(dir / px::kIndexFile, good);
    require(!cache.update(dir.u8string(), 0.5), "the throttled check reloaded");
    require(cache.update(dir.u8string(), 1.1) && cache.loaded() &&
                cache.catalog().rows.size() == 4,
            "a new index did not load after the throttle");
    write_text(dir / px::kIndexFile, "DLYVPIDX\tbroken\n");
    require(!cache.update(dir.u8string(), 2.2) && cache.catalog().rows.size() == 4,
            "a malformed rewrite dropped the last good list");
    write_text(dir / px::kIndexFile, head + "1" + tail + row0);
    require(!cache.update(dir.u8string(), 2.3), "the throttle was skipped");
    cache.force_check();
    require(cache.update(dir.u8string(), 2.3) && cache.catalog().rows.size() == 1,
            "force_check did not bypass the 1 s throttle");
    std::error_code error;
    std::filesystem::remove(dir / px::kIndexFile, error);
    require(cache.update(dir.u8string(), 3.4) && !cache.loaded() &&
                cache.catalog().rows.empty(),
            "a removed index did not empty the list");
#ifdef _WIN32
    SetEnvironmentVariableA("DOLLY_PARTICLE_CATALOG_DIR", dir.u8string().c_str());
    require(px::default_dir() == dir.u8string(), "DOLLY_PARTICLE_CATALOG_DIR is ignored");
    SetEnvironmentVariableA("DOLLY_PARTICLE_CATALOG_DIR", nullptr);
    const std::string fallback = px::default_dir();
    const std::string suffix = "\\DeadlockDolly\\cache\\scene_sandbox";
    require(fallback.size() > suffix.size() &&
                fallback.compare(fallback.size() - suffix.size(), suffix.size(), suffix) == 0,
            "the particle index does not sit beside the model index");
#endif
    std::filesystem::remove_all(dir, error);
    // Particle thumbnail relpath matches dolly/vpk_particle_thumbs.py SHA-1 key.
    require(px::thumb_relpath("particles/abilities/dynamo/dynamo_singularity.vpcf") ==
                "thumbs/particles/67dc966d7a288b58.png",
            "particle thumb_relpath matches Python SHA-1");
    require(px::thumb_relpath("PARTICLES\\Abilities\\Dynamo\\dynamo_singularity.vpcf_c") ==
                "thumbs/particles/67dc966d7a288b58.png",
            "particle thumb_relpath normalizes case, slashes and _c suffix");
    require(px::thumb_relpath("").empty(), "empty particle path gives empty thumb_relpath");
    px::ParticleCatalog parsed_thumb;
    require(px::parse(good, parsed_thumb) && !parsed_thumb.rows.empty() &&
                parsed_thumb.rows[0].thumb == px::thumb_relpath(parsed_thumb.rows[0].path),
            "parsed particle rows carry thumb_relpath");
    std::puts("Sandbox catalog: particle index parse, filters and reload passed.");
}

int main() {
    try {
        test_parse_and_search();
        test_rejections();
        test_hero_names_and_aliases();
        test_cache_reload();
        test_pose_index();
        test_particle_index();
#ifdef _WIN32
        test_texture_cache();
#endif
    } catch (const std::exception& error) {
        std::fprintf(stderr, "sandbox_catalog_tests failed: %s\n", error.what());
        return 1;
    }
    std::puts("Sandbox catalog tests passed.");
    return 0;
}
