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
    std::string transcript;
    std::string transcript_lower;
};

struct ConversationChain {
    int index = 0;
    std::string chain_id;
    std::string title;
    std::string speakers;
    std::string subtitle;
    std::string first_quote;
    std::string title_lower;
    std::string search_lower;
    std::vector<std::string> hero_names;
    std::vector<std::string> hero_keys;
    std::vector<std::string> hero_lowers;
    std::vector<int> row_indices;  // indices into Catalog::rows
};

struct ConvoPartnerGroup {
    std::string partner_name;
    std::string partner_key;
    std::string partner_lower;
    std::string preview_quote;
    std::vector<int> convo_indices;  // indices into Catalog::conversations
};

struct ConvoHeroGroup {
    std::string hero_name;
    std::string hero_key;
    std::string hero_lower;
    int total_convos = 0;
    std::vector<ConvoPartnerGroup> partners;
};

struct Catalog {
    bool loaded = false;
    std::string index_path;
    std::uint64_t file_size = 0;
    std::int64_t file_mtime = 0;
    std::vector<SoundRow> rows;
    std::vector<ConversationChain> conversations;
    std::vector<ConvoHeroGroup> convo_heroes;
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
    // Require format 3 (populated offline VO transcripts) so stale v1/v2 caches
    // automatically trigger a fast background rescan from Python.
    const bool is_v3 = (line.rfind("DLYVSIDX\t3\t", 0) == 0);
    if (!is_v3)
        return false;
    const int expected_cols = 9;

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
        // 9 tab-separated columns (v2) or 8 (v1):
        // id, category, hero_key, hero_name, convo_id, turn, name, path[, transcript]
        std::string_view sv(line);
        std::string_view cols[9];
        std::size_t pos = 0;
        bool ok = true;
        for (int c = 0; c < expected_cols; ++c) {
            const std::size_t tab =
                (c < expected_cols - 1) ? sv.find('\t', pos) : std::string_view::npos;
            if (c < expected_cols - 1 && tab == std::string_view::npos) {
                ok = false;
                break;
            }
            cols[c] = (c < expected_cols - 1) ? sv.substr(pos, tab - pos) : sv.substr(pos);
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
        row.transcript = std::string(cols[8]);
        row.transcript_lower = to_lower_ascii(row.transcript);

        if (!row.hero_lower.empty()) {
            auto it = hero_by_lower.find(row.hero_lower);
            if (it == hero_by_lower.end() || row.category == Category::Voicelines)
                hero_by_lower[row.hero_lower] = row.hero_name;
        }
        const int idx_in_rows = int(fresh.rows.size());
        if (!row.convo_id.empty())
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
    // Keep every chain (including single-turn) in fresh.conversations so chain.index
    // matches Python's catalog.conversations[convo_idx] 1-to-1.
    fresh.conversations.reserve(groups.size());
    for (auto& kv : groups) {
        auto& indices = kv.second;
        if (indices.empty())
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
        chain.hero_names = seen_names;
        chain.hero_keys = seen_keys;
        if (seen_names.size() > 1) {
            for (std::size_t i = 0; i < seen_names.size(); ++i) {
                if (i)
                    chain.speakers += " & ";
                chain.speakers += seen_names[i];
            }
        } else if (!seen_names.empty()) {
            chain.speakers = seen_names[0];
        } else {
            chain.speakers = "Voiceline";
        }
        chain.title = chain.speakers + " \xC2\xB7 " + num_label;
        chain.title_lower = to_lower_ascii(chain.title);
        chain.search_lower = chain.title_lower;
        for (int ri : indices) {
            const auto& r = fresh.rows[ri];
            if (chain.first_quote.empty() && !r.transcript.empty())
                chain.first_quote = r.transcript;
            if (!r.transcript_lower.empty()) {
                chain.search_lower.push_back(' ');
                chain.search_lower += r.transcript_lower;
            }
        }
        chain.row_indices = std::move(indices);
        fresh.conversations.push_back(std::move(chain));
    }
    std::sort(fresh.conversations.begin(), fresh.conversations.end(),
              [](const ConversationChain& a, const ConversationChain& b) {
                  if (a.title_lower != b.title_lower)
                      return a.title_lower < b.title_lower;
                  return to_lower_ascii(a.chain_id) < to_lower_ascii(b.chain_id);
              });
    for (int i = 0; i < int(fresh.conversations.size()); ++i)
        fresh.conversations[i].index = i;

    // Build Character -> Partner Character -> Convo hierarchy (O(1) per-frame browse).
    // Only multi-turn chains (2+ lines) populate the Conversation browser tree while
    // chain.index stays aligned with Python's full catalog.conversations list.
    std::unordered_map<std::string, std::size_t> hero_group_idx;
    for (int ci = 0; ci < int(fresh.conversations.size()); ++ci) {
        const auto& c = fresh.conversations[ci];
        if (c.hero_names.empty() || c.row_indices.size() < 2)
            continue;
        for (std::size_t hi = 0; hi < c.hero_names.size(); ++hi) {
            const std::string& hname = c.hero_names[hi];
            const std::string& hkey = hi < c.hero_keys.size() ? c.hero_keys[hi] : std::string();
            const std::string& hlow = c.hero_lowers[hi];
            auto it = hero_group_idx.find(hlow);
            std::size_t gi = 0;
            if (it == hero_group_idx.end()) {
                gi = fresh.convo_heroes.size();
                hero_group_idx[hlow] = gi;
                ConvoHeroGroup g;
                g.hero_name = hname;
                g.hero_key = hkey;
                g.hero_lower = hlow;
                fresh.convo_heroes.push_back(std::move(g));
            } else {
                gi = it->second;
            }
            auto& grp = fresh.convo_heroes[gi];
            grp.total_convos += 1;

            // Partner name is the other speaker (or "Solo" if single-speaker chain).
            std::string pname = "Solo";
            std::string pkey;
            std::string plow = "solo";
            if (c.hero_names.size() > 1) {
                pname.clear();
                for (std::size_t pj = 0; pj < c.hero_names.size(); ++pj) {
                    if (pj == hi)
                        continue;
                    if (!pname.empty())
                        pname += " & ";
                    pname += c.hero_names[pj];
                    if (pkey.empty() && pj < c.hero_keys.size())
                        pkey = c.hero_keys[pj];
                }
                plow = to_lower_ascii(pname);
            }
            auto pit = std::find_if(grp.partners.begin(), grp.partners.end(),
                                    [&](const ConvoPartnerGroup& p) { return p.partner_lower == plow; });
            if (pit == grp.partners.end()) {
                ConvoPartnerGroup pg;
                pg.partner_name = std::move(pname);
                pg.partner_key = std::move(pkey);
                pg.partner_lower = std::move(plow);
                pg.preview_quote = c.first_quote;
                pg.convo_indices.push_back(ci);
                grp.partners.push_back(std::move(pg));
            } else {
                if (pit->preview_quote.empty() && !c.first_quote.empty())
                    pit->preview_quote = c.first_quote;
                pit->convo_indices.push_back(ci);
            }
        }
    }
    std::sort(fresh.convo_heroes.begin(), fresh.convo_heroes.end(),
              [](const ConvoHeroGroup& a, const ConvoHeroGroup& b) {
                  return a.hero_lower < b.hero_lower;
              });
    for (auto& g : fresh.convo_heroes) {
        std::sort(g.partners.begin(), g.partners.end(),
                  [](const ConvoPartnerGroup& a, const ConvoPartnerGroup& b) {
                      return a.partner_lower < b.partner_lower;
                  });
    }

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
