#pragma once
// Read-only C++ loader for dolly/vpk_sounds.py's vpk_sounds.idx (DLYVSIDX).
// Runs entirely off the disk cache written beside vpk_models.idx so the
// in-game + Library Audio tab lists all stock Voicelines, Conversations,
// Abilities, and Weapons with zero VPK I/O on the render thread.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dolly::sound_catalog {

enum class Category : std::uint8_t { Voicelines = 0, Abilities = 1, Weapons = 2 };

struct SoundRow {
    int id = 0;
    Category category = Category::Voicelines;
    std::string hero_key;
    std::string hero_name;
    std::string convo_id;
    int convo_turn = 0;
    std::string name;
    std::string name_lower;
    std::string hero_lower;
};

struct ConversationChain {
    int index = 0;
    std::string chain_id;
    std::string title;
    std::string speakers;
    std::string subtitle;
    std::string title_lower;
    std::vector<std::string> hero_lowers;
    std::vector<int> row_indices;  // indices into Catalog::rows
};

struct Catalog {
    bool loaded = false;
    std::string index_path;
    std::uint64_t file_size = 0;
    std::int64_t file_mtime = 0;
    std::vector<SoundRow> rows;
    std::vector<ConversationChain> conversations;
    std::vector<std::string> hero_names;  // index 0 = "All heroes", then sorted display names
    std::vector<std::string> hero_lowers;
};

inline std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        out.push_back(char(std::tolower(c)));
    return out;
}

inline bool load_index(const std::string& cache_dir, Catalog& out) {
    if (cache_dir.empty())
        return false;
    std::error_code ec;
    const std::filesystem::path idx = std::filesystem::path(cache_dir) / "vpk_sounds.idx";
    if (!std::filesystem::is_regular_file(idx, ec))
        return false;
    const std::uint64_t fsize = std::uint64_t(std::filesystem::file_size(idx, ec));
    const auto ftime = std::filesystem::last_write_time(idx, ec);
    const std::int64_t fmtime = ec ? 0 : std::int64_t(ftime.time_since_epoch().count());
    const std::string idx_str = idx.string();
    if (out.loaded && out.index_path == idx_str && out.file_size == fsize &&
        out.file_mtime == fmtime) {
        return true;
    }

    std::ifstream in(idx, std::ios::binary);
    if (!in)
        return false;
    std::string line;
    if (!std::getline(in, line))
        return false;
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    if (line.rfind("DLYVSIDX\t1\t", 0) != 0)
        return false;

    Catalog fresh;
    fresh.loaded = true;
    fresh.index_path = idx_str;
    fresh.file_size = fsize;
    fresh.file_mtime = fmtime;

    std::unordered_map<std::string, std::string> hero_by_lower;
    std::unordered_map<std::string, std::vector<int>> groups;

    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        // 8 tab-separated columns: id, category, hero_key, hero_name, convo_id, turn, name, path
        std::string_view sv(line);
        std::string_view cols[8];
        std::size_t pos = 0;
        bool ok = true;
        for (int c = 0; c < 8; ++c) {
            const std::size_t tab = (c < 7) ? sv.find('\t', pos) : std::string_view::npos;
            if (c < 7 && tab == std::string_view::npos) {
                ok = false;
                break;
            }
            cols[c] = (c < 7) ? sv.substr(pos, tab - pos) : sv.substr(pos);
            pos = tab + 1;
        }
        if (!ok)
            continue;

        SoundRow row;
        row.id = std::atoi(std::string(cols[0]).c_str());
        if (cols[1] == "Voicelines")
            row.category = Category::Voicelines;
        else if (cols[1] == "Abilities")
            row.category = Category::Abilities;
        else if (cols[1] == "Weapons")
            row.category = Category::Weapons;
        else
            continue;
        row.hero_key = std::string(cols[2]);
        row.hero_name = std::string(cols[3]);
        row.convo_id = std::string(cols[4]);
        row.convo_turn = std::atoi(std::string(cols[5]).c_str());
        row.name = std::string(cols[6]);
        row.name_lower = to_lower_ascii(row.name);
        row.hero_lower = to_lower_ascii(row.hero_name);

        if (!row.hero_lower.empty()) {
            auto it = hero_by_lower.find(row.hero_lower);
            if (it == hero_by_lower.end() || row.category == Category::Voicelines)
                hero_by_lower[row.hero_lower] = row.hero_name;
        }
        const int idx_in_rows = int(fresh.rows.size());
        if (!row.convo_id.empty() && row.convo_turn > 0)
            groups[row.convo_id].push_back(idx_in_rows);
        fresh.rows.push_back(std::move(row));
    }

    // Sorted unique heroes (index 0 = "All heroes")
    std::vector<std::pair<std::string, std::string>> sorted_heroes(hero_by_lower.begin(),
                                                                   hero_by_lower.end());
    std::sort(sorted_heroes.begin(), sorted_heroes.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    fresh.hero_names.push_back("All heroes");
    fresh.hero_lowers.push_back("");
    for (auto& kv : sorted_heroes) {
        fresh.hero_lowers.push_back(std::move(kv.first));
        fresh.hero_names.push_back(std::move(kv.second));
    }

    // Stitch conversations identically to dolly/vpk_sounds.py::_build_chains
    fresh.conversations.reserve(groups.size());
    for (auto& kv : groups) {
        auto& indices = kv.second;
        if (indices.size() < 2)
            continue;
        std::sort(indices.begin(), indices.end(), [&](int a, int b) {
            const auto& ra = fresh.rows[a];
            const auto& rb = fresh.rows[b];
            if (ra.convo_turn != rb.convo_turn)
                return ra.convo_turn < rb.convo_turn;
            if (ra.hero_key != rb.hero_key)
                return ra.hero_key < rb.hero_key;
            return ra.id < rb.id;
        });
        ConversationChain chain;
        chain.chain_id = kv.first;
        std::vector<std::string> seen_keys;
        std::vector<std::string> seen_names;
        for (int ri : indices) {
            const auto& r = fresh.rows[ri];
            if (std::find(seen_keys.begin(), seen_keys.end(), r.hero_key) == seen_keys.end()) {
                seen_keys.push_back(r.hero_key);
                seen_names.push_back(r.hero_name);
                chain.hero_lowers.push_back(r.hero_lower);
            }
        }
        // Parse trailing "convoNN" for clean subtitle ("Convo 01")
        std::string num_label = chain.chain_id;
        const std::size_t cpos = chain.chain_id.rfind("convo");
        if (cpos != std::string::npos && cpos + 5 < chain.chain_id.size()) {
            bool all_digits = true;
            for (std::size_t k = cpos + 5; k < chain.chain_id.size(); ++k)
                if (!std::isdigit(static_cast<unsigned char>(chain.chain_id[k])))
                    all_digits = false;
            if (all_digits) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "Convo %02d",
                              std::atoi(chain.chain_id.c_str() + cpos + 5));
                num_label = buf;
            }
        }
        chain.subtitle = num_label;
        if (seen_names.size() > 1) {
            for (std::size_t i = 0; i < seen_names.size(); ++i) {
                if (i)
                    chain.speakers += " \xE2\x86\x94 ";
                chain.speakers += seen_names[i];
            }
        } else if (!seen_names.empty()) {
            chain.speakers = seen_names[0];
        } else {
            chain.speakers = "Voiceline";
        }
        chain.title = chain.speakers + " \xC2\xB7 " + num_label;
        chain.title_lower = to_lower_ascii(chain.title);
        chain.row_indices = std::move(indices);
        fresh.conversations.push_back(std::move(chain));
    }
    std::sort(fresh.conversations.begin(), fresh.conversations.end(),
              [](const ConversationChain& a, const ConversationChain& b) {
                  if (a.title_lower != b.title_lower)
                      return a.title_lower < b.title_lower;
                  return a.chain_id < b.chain_id;
              });
    for (int i = 0; i < int(fresh.conversations.size()); ++i)
        fresh.conversations[i].index = i;

    out = std::move(fresh);
    return true;
}

inline bool matches_tokens(const std::string& haystack, const std::vector<std::string>& tokens) {
    for (const auto& tok : tokens) {
        if (haystack.find(tok) == std::string::npos)
            return false;
    }
    return true;
}

inline std::vector<std::string> split_query(const char* query) {
    std::vector<std::string> tokens;
    if (!query || !query[0])
        return tokens;
    std::string cur;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(query); *p; ++p) {
        if (std::isspace(*p)) {
            if (!cur.empty()) {
                tokens.push_back(std::move(cur));
                cur.clear();
            }
        } else {
            cur.push_back(char(std::tolower(*p)));
        }
    }
    if (!cur.empty())
        tokens.push_back(std::move(cur));
    return tokens;
}

}  // namespace dolly::sound_catalog
