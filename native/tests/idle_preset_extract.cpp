// Offline idle-preset extractor for tools/rig_presets.py (not a CTest).
//
// Reads Deadlock's own pak01_dir.vpk with Dolly's native readers: each
// listed model's `.vmdl_c` bind skeleton (rig::load_model_resource) and the
// first frame of its stand-idle `.vnmclip_c` (vnmclip::load_clip), and writes
// both as JSON for the Python side to filter, round and store.
//
//   idle_preset_extract --pak pak01_dir.vpk --list presets.txt --out frames.json
//
// `presets.txt` holds one "slug model clips" row per preset: model
// "models/.../x.vmdl" and the stand-idle clip stems to try, most wanted first
// ("weapon_stand_idle|weapon_idle"). The first non-additive clip found (exact
// stem, else a character-prefixed "x_weapon_stand_idle"), in the model's own
// clip directories and then in any other directory animating the same
// skeleton, is sampled at frame 0 by vnmclip::sample_clip, in place, on the
// model's bind skeleton (directly: the clip animates the model's own skeleton).
#include "dolly_rig_constraints.hpp"
#include "dolly_rig_pose.hpp"
#include "dolly_vnmclip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace vc = dolly::vnmclip;
using dolly::rig::BoneTransform;
using dolly::rig::Skeleton;

struct Row {
    std::string slug, model, clip;
};

std::string json_string(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x", unsigned(c));
            out += buffer;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

std::string json_float(double value) {
    if (!std::isfinite(value))
        return "null";
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.9g", value);
    return buffer;
}

std::string transform_json(const BoneTransform& t) {
    return "[" + json_float(t.rotation.x) + "," + json_float(t.rotation.y) + "," +
           json_float(t.rotation.z) + "," + json_float(t.rotation.w) + "," +
           json_float(t.position[0]) + "," + json_float(t.position[1]) + "," +
           json_float(t.position[2]) + "," + json_float(t.scale) + "]";
}

// Clip paths of `dirs` (generated "+non_additive" variants left out), sorted.
std::vector<std::string> clips_of(const vc::ClipLibrary& library,
                                  const std::vector<std::string>& dirs) {
    std::vector<std::string> paths;
    for (const auto& dir : dirs)
        if (const auto* files = library.clips_in(dir))
            for (const auto& file : *files)
                if (file.name.find("+non_additive") == std::string::npos)
                    paths.push_back(dir + "/" + file.name);
    std::sort(paths.begin(), paths.end());
    return paths;
}

// The first non-additive clip named by `wanted` ("a|b|c", most wanted first):
// the model's own clip directories first, then any other directory animating
// the same skeleton. Null when none is there.
std::shared_ptr<const vc::DecodedClip> find_clip(const vc::ClipLibrary& library,
                                                 const std::string& model,
                                                 const std::string& wanted,
                                                 std::string& stem) {
    std::vector<std::string> names;
    for (std::size_t at = 0; at <= wanted.size();) {
        const std::size_t bar = std::min(wanted.find('|', at), wanted.size());
        if (bar > at)
            names.push_back(wanted.substr(at, bar - at));
        at = bar + 1;
    }
    const std::vector<std::string> own_dirs = vc::hero_clip_dirs(library, model + "_c");
    std::vector<std::string> shared_dirs;
    const std::string skeleton = library.model_skeleton(model + "_c");
    if (!skeleton.empty()) {
        vc::ClipLibrary::Batch batch(library);
        for (const auto& dir : library.clip_dirs())
            if (std::find(own_dirs.begin(), own_dirs.end(), dir) == own_dirs.end() &&
                library.dir_skeleton(dir, &batch) == skeleton)
                shared_dirs.push_back(dir);
    }
    const std::vector<std::string>* const searches[] = {&own_dirs, &shared_dirs};
    for (const std::vector<std::string>* dirs : searches) {
        const std::vector<std::string> paths = clips_of(library, *dirs);
        // Exact stems first, then a character-prefixed one ("x_weapon_stand_idle").
        for (const bool prefixed : {false, true})
            for (const auto& name : names)
                for (const auto& path : paths) {
                    const std::string found = vc::clip_stem(path);
                    if (prefixed ? !(found.size() > name.size() + 1 &&
                                     found.compare(found.size() - name.size() - 1,
                                                   std::string::npos, "_" + name) == 0)
                                 : found != name)
                        continue;
                    std::string error;
                    auto clip = vc::load_clip(library, path, &error);
                    if (clip && clip->valid() && clip->skeleton && !clip->additive) {
                        stem = found;
                        return clip;
                    }
                }
    }
    return nullptr;
}

bool same(const BoneTransform& a, const BoneTransform& b) {
    for (int i = 0; i < 3; ++i)
        if (std::abs(a.position[i] - b.position[i]) > 1e-4f)
            return false;
    const float dot = a.rotation.x * b.rotation.x + a.rotation.y * b.rotation.y +
                      a.rotation.z * b.rotation.z + a.rotation.w * b.rotation.w;
    return std::abs(dot) > 1.0f - 1e-7f;
}

std::string extract(const vc::ClipLibrary& library, const Row& row, std::string& error) {
    std::vector<std::uint8_t> bytes;
    if (!library.read(row.model + "_c", bytes)) {
        error = "cannot read " + row.model + "_c";
        return {};
    }
    dolly::rig::ModelResource model;
    if (!dolly::rig::load_model_resource(bytes.data(), bytes.size(), model, &error))
        return {};
    std::string stem;
    const auto clip = find_clip(library, row.model, row.clip, stem);
    if (!clip) {
        error = "no stand-idle clip among " + row.clip;
        return {};
    }
    const std::string& path = clip->path;
    const Skeleton& bind = model.skeleton;
    vc::ClipBinding binding;
    if (!vc::make_binding(*clip, bind, binding)) {
        error = path + " does not bind to " + row.model;
        return {};
    }
    // The clip animates the model's own animation skeleton (every searched
    // directory shares it), so its tracks are the model's own bone locals:
    // sample them directly, never retargeted, even where a few bind
    // proportions differ (Mina).
    const bool retargeted = !binding.same_skeleton;
    binding.same_skeleton = true;
    std::fill(binding.offset_scale.begin(), binding.offset_scale.end(), 1.0f);
    binding.target_bind.clear();
    // Frame 0 as Dolly's clip player poses it on the model (in place).
    std::vector<BoneTransform> posed(bind.size());
    if (!vc::sample_clip(*clip, binding, bind, 0.0, false, true, posed.data(), posed.size())) {
        error = path + " does not sample";
        return {};
    }
    const Skeleton& clip_skeleton = *clip->skeleton;
    std::ostringstream out;
    out << "{\"slug\":" << json_string(row.slug) << ",\"model\":" << json_string(row.model)
        << ",\"clip\":" << json_string(stem) << ",\"clip_path\":" << json_string(path)
        << ",\"clip_skeleton\":" << json_string(clip->skeleton_id)
        << ",\"proportions_differ\":" << (retargeted ? "true" : "false")
        << ",\"frames\":" << clip->frame_count << ",\"bones\":[";
    // [name, parent, bind, frame 0, driven by a track, the track moves, the
    // track is a clip root, the track's own frame-0 local, its clip parent]
    for (std::size_t i = 0; i < bind.size(); ++i) {
        const int track = i < binding.track.size() ? binding.track[i] : -1;
        bool moves = false;
        if (track >= 0) {
            const BoneTransform first = clip->frame_track(0, std::uint32_t(track));
            for (std::uint32_t frame = 1; frame < clip->frame_count && !moves; ++frame)
                moves = !same(first, clip->frame_track(frame, std::uint32_t(track)));
        }
        out << (i ? "," : "") << "[" << json_string(bind.names[i]) << "," << bind.parents[i]
            << "," << transform_json(bind.bind_local[i]) << "," << transform_json(posed[i]) << ","
            << (track >= 0 ? "true" : "false") << "," << (moves ? "true" : "false") << ","
            << (track >= 0 && clip->track_parents[std::size_t(track)] < 0 ? "true" : "false")
            << ","
            << (track >= 0 ? transform_json(clip->frame_track(0, std::uint32_t(track)))
                           : std::string("null"))
            << ","
            << json_string(track >= 0 && clip->track_parents[std::size_t(track)] >= 0
                               ? clip_skeleton.names[std::size_t(
                                     clip->track_parents[std::size_t(track)])]
                               : std::string())
            << "]";
    }
    out << "]}";
    return out.str();
}

}  // namespace

int main(int argc, char** argv) {
    std::filesystem::path pak, list, out_path;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string key = argv[i];
        if (key == "--pak")
            pak = argv[i + 1];
        else if (key == "--list")
            list = argv[i + 1];
        else if (key == "--out")
            out_path = argv[i + 1];
    }
    if (pak.empty() || list.empty() || out_path.empty()) {
        std::fprintf(stderr, "usage: idle_preset_extract --pak PAK --list FILE --out FILE\n");
        return 2;
    }
    std::string error;
    const auto library = vc::ClipLibrary::open(pak, &error);
    if (!library) {
        std::fprintf(stderr, "cannot open %s: %s\n", pak.string().c_str(), error.c_str());
        return 1;
    }
    std::ifstream input(list);
    std::vector<Row> rows;
    for (Row row; input >> row.slug >> row.model >> row.clip;)
        rows.push_back(row);
    std::ofstream output(out_path, std::ios::binary);
    if (!output) {
        std::fprintf(stderr, "cannot open output %s\n", out_path.string().c_str());
        return 1;
    }
    output << "[\n";
    int failed = 0;
    bool first = true;
    for (const Row& row : rows) {
        error.clear();
        const std::string text = extract(*library, row, error);
        if (text.empty()) {
            std::fprintf(stderr, "%s: %s\n", row.slug.c_str(), error.c_str());
            ++failed;
            continue;
        }
        output << (first ? "" : ",\n") << text;
        first = false;
    }
    output << "\n]\n";
    output.flush();
    if (!output) {
        std::fprintf(stderr, "write failed for %s\n", out_path.string().c_str());
        return 1;
    }
    std::printf("%zu presets, %d failed\n", rows.size() - std::size_t(failed), failed);
    return failed ? 1 : 0;
}
