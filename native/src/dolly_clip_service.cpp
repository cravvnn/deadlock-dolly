#include "dolly_clip_service.hpp"

#include "dolly_attach.hpp"
#include "dolly_stage_fx_meta.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace dolly::clip_service {
namespace {

namespace vc = vnmclip;
using scene_sandbox_runtime::ClipCatalog;
using scene_sandbox_runtime::ClipRow;

constexpr std::size_t kCacheClips = 32;
constexpr std::size_t kMaxPrepared = 48;
constexpr unsigned kIndexThreads = 2;

std::string lowered(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
        else if (c == '\\')
            c = '/';
    }
    return out;
}

std::string model_key(std::string_view model) {
    std::string key = lowered(model);
    if (key.rfind("models/dolly_stock/", 0) == 0)
        key.erase(7, 12);
    if (key.size() > 2 && key.compare(key.size() - 2, 2, "_c") == 0)
        key.resize(key.size() - 2);
    return key;
}

struct PrepareKey {
    const Shape* shape;
    std::uint32_t id;
    bool operator<(const PrepareKey& other) const noexcept {
        return shape != other.shape ? shape < other.shape : id < other.id;
    }
};
struct PrepareSlot {
    State state = State::Loading;
    std::shared_ptr<const Shape> shape;  // keeps the key's pointer alive
    std::shared_ptr<const Prepared> prepared;
    std::uint64_t used = 0;
};
struct ConstraintSlot {
    State state = State::Loading;
    std::shared_ptr<const Shape> shape;  // keeps the key's pointer alive
    std::shared_ptr<const rig::ConstraintRig> rig;
    std::shared_ptr<const rig::ClothFeModel> cloth;  // null: no FE description
    std::uint64_t used = 0;
};
// What the worker keeps per model path: its constraint list and its cloth
// description (null when it has none or it cannot be parsed).
struct ModelRules {
    std::shared_ptr<const rig::ConstraintList> list;
    std::shared_ptr<const rig::ClothFeModel> cloth;
};
constexpr std::size_t kMaxConstraintSlots = 64;
constexpr std::size_t kMaxConstraintModels = 32;
// Bodygroups, one small entry per model path (a few dozen names at most).
struct MeshSlot {
    State state = State::Loading;
    std::shared_ptr<const rig::MeshGroups> groups;
};
constexpr std::size_t kMaxMeshModels = 128;
// Stage FX size specs, one small entry per effect path.
struct FxSlot {
    State state = State::Loading;
    std::shared_ptr<const stage_fx::SizeSpec> spec;
};
constexpr std::size_t kMaxFxPaths = 256;
struct CatalogRequest {
    std::string model;
    bool shared = false;
    std::string hint;
};

class Worker {
public:
    // stop() runs from the runtime's shutdown; never join from a static
    // destructor (it can run under the loader lock).
    ~Worker() {
        if (thread_.joinable())
            thread_.detach();
    }

    void configure(const std::filesystem::path& vpk, const std::filesystem::path& cache) {
        std::lock_guard<std::mutex> lock(mutex_);
        forced_vpk_ = vpk;
        cache_dir_ = cache;
        forced_ = true;
    }

    std::shared_ptr<const ClipCatalog> catalog(const std::string& model_input, bool shared,
                                               const std::string& hint) {
        const std::string model = model_key(model_input);
        std::unique_lock<std::mutex> lock(mutex_);
        for (const auto& entry : catalogs_)
            if (entry && entry->model == model && entry->shared == shared)
                return entry;
        const bool queued = pending_catalog_ && pending_catalog_->model == model &&
                            pending_catalog_->shared == shared;
        const bool running = running_catalog_.model == model && running_catalog_.shared == shared &&
                             busy_catalog_;
        if (!queued && !running) {
            pending_catalog_ = CatalogRequest{model, shared, hint};
            start_locked();
            wake_.notify_all();
        }
        auto loading = std::make_shared<ClipCatalog>();
        loading->model = model;
        loading->shared = shared;
        return loading;
    }

    State prepared(const std::shared_ptr<const Shape>& shape, std::uint32_t id,
                   std::shared_ptr<const Prepared>& out) {
        if (!shape || !id)
            return State::Failed;
        std::unique_lock<std::mutex> lock(mutex_);
        const PrepareKey key{shape.get(), id};
        auto it = prepared_.find(key);
        if (it != prepared_.end()) {
            it->second.used = ++clock_;
            out = it->second.prepared;
            return it->second.state;
        }
        PrepareSlot slot;
        slot.shape = shape;
        slot.used = ++clock_;
        prepared_.emplace(key, std::move(slot));
        prepare_queue_.push_back(key);
        trim_locked();
        start_locked();
        wake_.notify_all();
        return State::Loading;
    }

    State constraints(const std::shared_ptr<const Shape>& shape,
                      std::shared_ptr<const rig::ConstraintRig>& out,
                      std::shared_ptr<const rig::ClothFeModel>* cloth) {
        if (!shape || !shape->bind)
            return State::Failed;
        std::unique_lock<std::mutex> lock(mutex_);
        auto it = constraint_slots_.find(shape.get());
        if (it != constraint_slots_.end()) {
            it->second.used = ++clock_;
            out = it->second.rig;
            if (cloth)
                *cloth = it->second.cloth;
            return it->second.state;
        }
        // Forget the least recently used finished slot past the cap.
        while (constraint_slots_.size() >= kMaxConstraintSlots) {
            auto oldest = constraint_slots_.end();
            for (auto at = constraint_slots_.begin(); at != constraint_slots_.end(); ++at)
                if (at->second.state != State::Loading &&
                    (oldest == constraint_slots_.end() || at->second.used < oldest->second.used))
                    oldest = at;
            if (oldest == constraint_slots_.end())
                break;
            constraint_slots_.erase(oldest);
        }
        ConstraintSlot slot;
        slot.shape = shape;
        slot.used = ++clock_;
        constraint_slots_.emplace(shape.get(), std::move(slot));
        constraint_queue_.push_back(shape.get());
        start_locked();
        wake_.notify_all();
        return State::Loading;
    }

    State mesh_groups(const std::string& model, std::shared_ptr<const rig::MeshGroups>& out) {
        if (model.empty())
            return State::Failed;
        std::unique_lock<std::mutex> lock(mutex_);
        auto it = mesh_slots_.find(model);
        if (it != mesh_slots_.end()) {
            out = it->second.groups;
            return it->second.state;
        }
        if (mesh_slots_.size() >= kMaxMeshModels) {
            // Forget the finished entries; a later spawn reads its model again.
            for (auto at = mesh_slots_.begin(); at != mesh_slots_.end();)
                at = at->second.state == State::Loading ? std::next(at) : mesh_slots_.erase(at);
        }
        mesh_slots_.emplace(model, MeshSlot{});
        mesh_queue_.push_back(model);
        start_locked();
        wake_.notify_all();
        return State::Loading;
    }

    State fx_size_spec(const std::string& input, std::shared_ptr<const stage_fx::SizeSpec>& out) {
        std::string path = lowered(input);
        if (path.size() > 2 && path.compare(path.size() - 2, 2, "_c") == 0)
            path.resize(path.size() - 2);
        if (!stage_fx::valid_path(path.c_str()))
            return State::Failed;
        std::unique_lock<std::mutex> lock(mutex_);
        auto it = fx_slots_.find(path);
        if (it != fx_slots_.end()) {
            out = it->second.spec;
            return it->second.state;
        }
        if (fx_slots_.size() >= kMaxFxPaths) {
            // Forget the finished entries; a later cue reads its effect again.
            for (auto at = fx_slots_.begin(); at != fx_slots_.end();)
                at = at->second.state == State::Loading ? std::next(at) : fx_slots_.erase(at);
        }
        fx_slots_.emplace(path, FxSlot{});
        fx_queue_.push_back(path);
        start_locked();
        if (!thread_.joinable()) {
            fx_queue_.pop_back();
            fx_slots_.erase(path);
            return State::Failed;
        }
        wake_.notify_all();
        return State::Loading;
    }

    // -1 until clip `id` has been decoded, then 1 when its last frame repeats
    // the first (vnmclip::DecodedClip::seamless), else 0. Never decodes.
    int seamless(std::uint32_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = seamless_.find(id);
        return found == seamless_.end() ? -1 : (found->second ? 1 : 0);
    }

    // -1 until clip `id` has been decoded, then 1 when it carries root motion
    // (native, foot-plant, or velocity fallback), else 0. Never decodes.
    MotionMeta motion_info(std::uint32_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = root_motion_.find(id);
        return found == root_motion_.end() ? MotionMeta{} : found->second;
    }

    int root_motion(std::uint32_t id) {
        const MotionMeta m = motion_info(id);
        return m.state < 0 ? -1 : (m.state > 0 ? 1 : 0);
    }

    bool wait_idle(int timeout_ms) {
        std::unique_lock<std::mutex> lock(mutex_);
        return idle_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] {
            return !pending_catalog_ && prepare_queue_.empty() && constraint_queue_.empty() &&
                   mesh_queue_.empty() && fx_queue_.empty() && !busy_catalog_ &&
                   !busy_prepare_ && !busy_constraints_ && !busy_mesh_ && !busy_fx_;
        });
    }

    void stop() noexcept {
        std::thread thread;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            wake_.notify_all();
            thread = std::move(thread_);
        }
        if (thread.joinable())
            thread.join();
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = false;
        pending_catalog_.reset();
        prepare_queue_.clear();
        prepared_.clear();
        constraint_queue_.clear();
        constraint_slots_.clear();
        constraint_lists_.clear();
        mesh_queue_.clear();
        mesh_slots_.clear();
        fx_queue_.clear();
        fx_slots_.clear();
        catalogs_.clear();
        cache_.reset();
        library_.reset();
        library_failed_ = false;
        id_paths_.clear();
        seamless_.clear();
        root_motion_.clear();
        forced_ = false;
        forced_vpk_.clear();
        cache_dir_.clear();
    }

private:
    void start_locked() {
        if (thread_.joinable() || stopping_)
            return;
        try {
            thread_ = std::thread([this] { run(); });
        } catch (...) {
        }
    }

    void trim_locked() {
        while (prepared_.size() > kMaxPrepared) {
            auto oldest = prepared_.end();
            for (auto it = prepared_.begin(); it != prepared_.end(); ++it)
                if (it->second.state != State::Loading &&
                    (oldest == prepared_.end() || it->second.used < oldest->second.used))
                    oldest = it;
            if (oldest == prepared_.end())
                return;
            prepared_.erase(oldest);
        }
    }

    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stopping_) {
            // Constraint lists first: one small read per spawned character,
            // and its rig waits on it.
            if (!constraint_queue_.empty()) {
                const Shape* key = constraint_queue_.front();
                constraint_queue_.pop_front();
                auto it = constraint_slots_.find(key);
                if (it == constraint_slots_.end())
                    continue;
                const auto shape = it->second.shape;
                busy_constraints_ = true;
                lock.unlock();
                std::shared_ptr<const rig::ConstraintRig> result;
                std::shared_ptr<const rig::ClothFeModel> cloth;
                bool ok = false;
                try {
                    ok = load_constraints(shape, result, cloth);
                } catch (...) {
                    ok = false;
                }
                lock.lock();
                busy_constraints_ = false;
                it = constraint_slots_.find(key);
                if (it != constraint_slots_.end()) {
                    it->second.rig = std::move(result);
                    it->second.cloth = std::move(cloth);
                    it->second.state = ok ? State::Ready : State::Failed;
                }
                idle_.notify_all();
                continue;
            }
            // Bodygroups next: one small read per spawned model path.
            if (!mesh_queue_.empty()) {
                const std::string model = std::move(mesh_queue_.front());
                mesh_queue_.pop_front();
                busy_mesh_ = true;
                lock.unlock();
                std::shared_ptr<const rig::MeshGroups> result;
                try {
                    result = load_mesh_groups(model);
                } catch (...) {
                    result.reset();
                }
                lock.lock();
                busy_mesh_ = false;
                auto it = mesh_slots_.find(model);
                if (it != mesh_slots_.end()) {
                    it->second.groups = std::move(result);
                    it->second.state = it->second.groups ? State::Ready : State::Failed;
                }
                idle_.notify_all();
                continue;
            }
            // Effect size specs: a few small reads per effect path.
            if (!fx_queue_.empty()) {
                const std::string path = std::move(fx_queue_.front());
                fx_queue_.pop_front();
                busy_fx_ = true;
                lock.unlock();
                std::shared_ptr<const stage_fx::SizeSpec> result;
                try {
                    result = load_fx_size_spec(path);
                } catch (...) {
                    result.reset();
                }
                lock.lock();
                busy_fx_ = false;
                auto it = fx_slots_.find(path);
                if (it != fx_slots_.end()) {
                    it->second.spec = std::move(result);
                    it->second.state = it->second.spec ? State::Ready : State::Failed;
                }
                idle_.notify_all();
                continue;
            }
            if (!prepare_queue_.empty()) {
                const PrepareKey key = prepare_queue_.front();
                prepare_queue_.pop_front();
                auto it = prepared_.find(key);
                if (it == prepared_.end())
                    continue;
                const auto shape = it->second.shape;
                busy_prepare_ = true;
                lock.unlock();
                std::shared_ptr<const Prepared> result;
                try {
                    result = prepare(shape, key.id);
                } catch (...) {
                    result.reset();
                }
                lock.lock();
                busy_prepare_ = false;
                it = prepared_.find(key);
                if (it != prepared_.end()) {
                    it->second.prepared = result;
                    it->second.state = result ? State::Ready : State::Failed;
                }
                idle_.notify_all();
                continue;
            }
            if (pending_catalog_) {
                running_catalog_ = *pending_catalog_;
                pending_catalog_.reset();
                busy_catalog_ = true;
                const CatalogRequest request = running_catalog_;
                lock.unlock();
                std::shared_ptr<ClipCatalog> result;
                try {
                    result = build_catalog(request);
                } catch (...) {
                    result = std::make_shared<ClipCatalog>();
                    result->model = request.model;
                    result->shared = request.shared;
                    result->failed = true;
                    result->error = "The clip index could not be built.";
                }
                lock.lock();
                busy_catalog_ = false;
                running_catalog_ = {};
                // Keep the newest four catalogs (own and shared of two heroes).
                catalogs_.insert(catalogs_.begin(), std::move(result));
                if (catalogs_.size() > 4)
                    catalogs_.resize(4);
                idle_.notify_all();
                continue;
            }
            idle_.notify_all();
            wake_.wait(lock);
        }
    }

    // Worker thread only.
    std::shared_ptr<const vc::ClipLibrary> library(const std::string& hint, std::string* error) {
        std::filesystem::path vpk;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (library_ || library_failed_)
                return library_;
            vpk = forced_ ? forced_vpk_ : game_vpk();
        }
        std::error_code ec;
        if (vpk.empty() || !std::filesystem::is_regular_file(vpk, ec))
            vpk = std::filesystem::u8path(hint);
        std::shared_ptr<vc::ClipLibrary> opened;
        if (!vpk.empty() && std::filesystem::is_regular_file(vpk, ec))
            opened = vc::ClipLibrary::open(vpk, error);
        else if (error)
            *error = "Deadlock's pak01_dir.vpk was not found.";
        std::lock_guard<std::mutex> lock(mutex_);
        library_ = opened;
        library_failed_ = !opened && !hint.empty();
        if (opened)
            cache_ = std::make_unique<vc::ClipCache>(vc::library_loader(opened), kCacheClips);
        return library_;
    }

    std::filesystem::path cache_dir() {
        std::lock_guard<std::mutex> lock(mutex_);
        return forced_ ? cache_dir_ : vc::default_cache_dir();
    }

    std::shared_ptr<ClipCatalog> build_catalog(const CatalogRequest& request) {
        const auto started = std::chrono::steady_clock::now();
        auto out = std::make_shared<ClipCatalog>();
        out->model = request.model;
        out->shared = request.shared;
        std::string error;
        const auto lib = library(request.hint, &error);
        if (!lib) {
            out->failed = true;
            out->error = error.empty() ? "The clip library is unavailable." : error;
            return out;
        }
        vc::IndexOptions options;
        options.cache_dir = cache_dir();
        options.threads = kIndexThreads;
        vc::ClipIndex own;
        if (!vc::build_hero_index(*lib, request.model, options, own, &error)) {
            out->failed = true;
            out->error = "No clips found for this character.";
            return out;
        }
        append_rows(own, true, std::string(), out->rows);
        out->own_count = std::uint32_t(out->rows.size());
        remember(own);
        if (request.shared) {
            std::shared_ptr<const rig::Skeleton> target;
            const std::string skeleton_id = lib->model_skeleton(request.model);
            if (!skeleton_id.empty())
                target = lib->skeleton(skeleton_id);
            const std::size_t own_core =
                target ? shared_core_bones(*target, *target) : std::size_t(0);
            std::map<std::string, std::vector<std::string>> groups;
            vc::ClipLibrary::Batch batch(*lib);
            for (const auto& dir : vc::shared_clip_dirs(*lib, own.dirs)) {
                if (!target || own_core < 8)
                    break;
                const std::string id = lib->dir_skeleton(dir, &batch);
                if (id.empty())
                    continue;
                const auto skeleton = lib->skeleton(id);
                // Retarget by bone name only onto a humanoid that shares most
                // of the character's core chain.
                if (!skeleton || shared_core_bones(*target, *skeleton) * 10 < own_core * 7)
                    continue;
                groups[owner_label(dir)].push_back(dir);
            }
            // "Shared" (animgraph2 and other common folders) first, then heroes.
            std::vector<std::pair<std::string, std::vector<std::string>>> ordered(groups.begin(),
                                                                                  groups.end());
            std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
                return (a.first == "Shared") > (b.first == "Shared");
            });
            for (const auto& [owner, dirs] : ordered) {
                vc::ClipIndex index;
                if (!vc::build_dir_index(*lib, dirs, "shared:" + lowered(owner), options, index,
                                         &error))
                    continue;
                append_rows(index, false, owner, out->rows);
                remember(index);
            }
        }
        out->ready = true;
        out->build_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - started)
                            .count();
        return out;
    }

    // Visible clip ids of an index, so a later prepare needs no directory scan.
    void remember(const vc::ClipIndex& index) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& clip : index.clips)
            id_paths_.emplace(clip.id, clip.play_path);
    }

    // Worker thread: the decodable path of clip `id` (its +non_additive
    // variant for an additive clip that has one).
    std::string resolve(const vc::ClipLibrary& lib, std::uint32_t id) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = id_paths_.find(id);
            if (it != id_paths_.end())
                return it->second;
        }
        // Not browsed yet (a saved shot): one pass over the directory names.
        std::unordered_map<std::uint32_t, std::string> found;
        std::vector<std::string> variants;
        for (const auto& dir : lib.clip_dirs()) {
            const auto* files = lib.clips_in(dir);
            if (!files)
                continue;
            for (const auto& file : *files) {
                const std::string path = dir + "/" + file.name;
                if (vc::is_non_additive_variant(path))
                    variants.push_back(path);
                else
                    found.emplace(vc::clip_id(path), path);
            }
        }
        for (const auto& variant : variants) {
            const std::string base = vc::base_clip_path(variant);
            if (!lib.exists(base))
                found.emplace(vc::clip_id(variant), variant);
        }
        const auto it = found.find(id);
        return it == found.end() ? std::string() : it->second;
    }

    // Worker thread: the model's constraint list and cloth description (read
    // once per model path, never on the game thread), the list bound to this
    // shape's skeleton. A cloth description that cannot be parsed only leaves
    // `cloth` null (the coat falls back to fitted body shapes).
    bool load_constraints(const std::shared_ptr<const Shape>& shape,
                          std::shared_ptr<const rig::ConstraintRig>& out,
                          std::shared_ptr<const rig::ClothFeModel>& cloth) {
        if (!shape || !shape->bind || shape->model.empty())
            return false;
        const std::string canonical = model_key(shape->model);
        ModelRules rules;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = constraint_lists_.find(canonical);
            if (it != constraint_lists_.end())
                rules = it->second;
        }
        if (!rules.list) {
            const auto lib = library(std::string(), nullptr);
            if (!lib)
                return false;
            std::vector<std::uint8_t> bytes;
            if (!lib->read(canonical + "_c", bytes))
                return false;
            rig::ModelResource model;
            if (!rig::load_model_resource(bytes.data(), bytes.size(), model))
                return false;
            rules.list = std::make_shared<const rig::ConstraintList>(std::move(model.constraints));
            try {
                const rig::ClothResourceReader reader = [&lib](const std::string& path,
                                                               std::vector<std::uint8_t>& data) {
                    return lib->read(path, data);
                };
                auto fe = std::make_shared<rig::ClothFeModel>();
                if (rig::load_cloth_fe(bytes.data(), bytes.size(), *fe, nullptr, &reader) &&
                    !fe->empty())
                    rules.cloth = std::move(fe);
            } catch (...) {
                rules.cloth.reset();
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (constraint_lists_.size() >= kMaxConstraintModels)
                constraint_lists_.clear();
            constraint_lists_.emplace(canonical, rules);
        }
        cloth = rules.cloth;
        out = bind_model_constraints(*rules.list, *shape->bind);
        return out != nullptr;
    }

    // Worker thread: a model's mesh groups and default mask from its DATA
    // block (never on the game thread).
    std::shared_ptr<const rig::MeshGroups> load_mesh_groups(const std::string& model) {
        const auto lib = library(std::string(), nullptr);
        if (!lib)
            return {};
        const std::string canonical = model_key(model);
        std::vector<std::uint8_t> bytes;
        if (!lib->read(canonical + "_c", bytes))
            return {};
        auto groups = std::make_shared<rig::MeshGroups>();
        if (!rig::load_mesh_groups(bytes.data(), bytes.size(), *groups))
            return {};
        return groups;
    }

    // Worker thread: an effect's size spec from its compiled definition and
    // its children (never on the game or overlay thread).
    std::shared_ptr<const stage_fx::SizeSpec> load_fx_size_spec(const std::string& path) {
        const auto lib = library(std::string(), nullptr);
        if (!lib)
            return {};
        std::vector<std::uint8_t> bytes;
        if (!lib->read(path + "_c", bytes))
            return {};
        const stage_fx::ParticleReader read = [&lib](const std::string& child,
                                                     std::vector<std::uint8_t>& out) {
            return lib->read(child, out);
        };
        auto spec = std::make_shared<stage_fx::SizeSpec>();
        if (!stage_fx::load_size_spec(bytes.data(), bytes.size(), read, *spec))
            return {};
        return spec;
    }

    std::shared_ptr<const Prepared> prepare(const std::shared_ptr<const Shape>& shape,
                                            std::uint32_t id) {
        if (!shape || !shape->bind)
            return {};
        const auto lib = library(std::string(), nullptr);
        if (!lib)
            return {};
        std::string path = resolve(*lib, id);
        if (path.empty())
            return {};
        vc::ClipCache* cache = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cache = cache_.get();
        }
        if (!cache)
            return {};
        auto clip = cache->get(path);
        if (clip && clip->additive && !vc::is_non_additive_variant(path)) {
            // The generated variant is the playable, non-additive clip.
            const std::string suffix = ".vnmclip_c";
            if (path.size() > suffix.size()) {
                const std::string variant =
                    path.substr(0, path.size() - suffix.size()) + ".vnmclip+non_additive.vnmclip_c";
                if (lib->exists(variant))
                    if (auto other = cache->get(variant))
                        clip = std::move(other);
            }
        }
        if (!clip || !clip->valid())
            return {};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            seamless_[id] = clip->seamless;
            root_motion_[id] = MotionMeta{
                clip->has_root_motion ? std::max(1, int(clip->root_motion_source)) : 0,
                std::isfinite(clip->average_speed) ? clip->average_speed : 0.0f,
                clip->locomotion_default_tie,
            };
        }
        auto result = std::make_shared<Prepared>();
        result->id = id;
        result->clip = clip;
        if (!vc::make_binding(*clip, *shape->bind, result->binding))
            return {};
        result->retargeted = !result->binding.same_skeleton;
        result->attach = kept_attachments(shape->attach, result->binding);
        return result;
    }

    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::thread thread_;
    bool stopping_ = false;
    bool forced_ = false;
    std::filesystem::path forced_vpk_, cache_dir_;
    std::shared_ptr<const vc::ClipLibrary> library_;
    bool library_failed_ = false;
    std::unique_ptr<vc::ClipCache> cache_;
    std::optional<CatalogRequest> pending_catalog_;
    CatalogRequest running_catalog_;
    bool busy_catalog_ = false, busy_prepare_ = false, busy_constraints_ = false;
    bool busy_mesh_ = false;
    bool busy_fx_ = false;
    std::unordered_map<std::string, FxSlot> fx_slots_;
    std::deque<std::string> fx_queue_;
    std::unordered_map<std::string, MeshSlot> mesh_slots_;
    std::deque<std::string> mesh_queue_;
    std::map<const Shape*, ConstraintSlot> constraint_slots_;
    std::deque<const Shape*> constraint_queue_;
    std::unordered_map<std::string, ModelRules> constraint_lists_;
    std::vector<std::shared_ptr<const ClipCatalog>> catalogs_;
    std::map<PrepareKey, PrepareSlot> prepared_;
    std::deque<PrepareKey> prepare_queue_;
    std::unordered_map<std::uint32_t, std::string> id_paths_;
    // Decoded clips' loop seam (clip id -> DecodedClip::seamless), kept past
    // the LRU so a badge never flickers when a clip is evicted.
    std::unordered_map<std::uint32_t, bool> seamless_;
    // Decoded clips' baked travel (clip id -> DecodedClip::has_root_motion).
    std::unordered_map<std::uint32_t, MotionMeta> root_motion_;
    std::uint64_t clock_ = 0;
};

Worker& worker() {
    static Worker instance;
    return instance;
}

}  // namespace

std::vector<rig::Attachment> kept_attachments(const std::vector<rig::Attachment>& attach,
                                              const vnmclip::ClipBinding& binding) {
    std::vector<rig::Attachment> kept;
    for (const auto& a : attach) {
        const bool driven = a.bone >= 0 && std::size_t(a.bone) < binding.track.size() &&
                            binding.track[std::size_t(a.bone)] >= 0;
        if (!(binding.same_skeleton && driven))
            kept.push_back(a);
    }
    return kept;
}

std::string owner_label(std::string_view dir_input) {
    const std::string dir = lowered(dir_input);
    const std::size_t heroes = dir.find("/heroes_");
    if (heroes == std::string::npos)
        return "Shared";
    const std::size_t start = dir.find('/', heroes + 1);
    if (start == std::string::npos)
        return "Shared";
    const std::size_t end = dir.find('/', start + 1);
    std::string folder = dir.substr(start + 1, end == std::string::npos ? std::string::npos
                                                                        : end - start - 1);
    // "lash_v2" -> "lash", "hornet_v3" -> "hornet".
    const std::size_t version = folder.rfind("_v");
    if (version != std::string::npos && version + 2 < folder.size() &&
        folder.find_first_not_of("0123456789", version + 2) == std::string::npos)
        folder.resize(version);
    if (folder.empty())
        return "Shared";
    if (const char* name = attach_hero_name(folder.c_str()))
        return name;
    folder[0] = char(folder[0] >= 'a' && folder[0] <= 'z' ? folder[0] - 32 : folder[0]);
    return folder;
}

std::size_t shared_core_bones(const rig::Skeleton& a, const rig::Skeleton& b) {
    static constexpr const char* kCore[]{
        "pelvis",      "spine_0",     "spine_1",     "spine_2",     "spine_3",
        "neck_0",      "head",        "clavicle_l",  "clavicle_r",  "arm_upper_l",
        "arm_upper_r", "arm_lower_l", "arm_lower_r", "hand_l",      "hand_r",
        "leg_upper_l", "leg_upper_r", "leg_lower_l", "leg_lower_r", "ankle_l",
        "ankle_r"};
    const auto has = [](const rig::Skeleton& s, std::uint32_t key) {
        for (const auto& name : s.names)
            if (rig::bone_key(name) == key)
                return true;
        return false;
    };
    std::size_t count = 0;
    for (const char* name : kCore) {
        const std::uint32_t key = rig::bone_key(name);
        count += has(a, key) && has(b, key);
    }
    return count;
}

void append_rows(const vnmclip::ClipIndex& index, bool own, const std::string& owner,
                 std::vector<ClipRow>& rows) {
    rows.reserve(rows.size() + index.clips.size());
    for (const auto& clip : index.clips) {
        ClipRow row;
        row.id = clip.id;
        row.category = std::uint8_t(std::min<unsigned>(unsigned(clip.category),
                                                        scene_sandbox_runtime::kClipCategoryCount -
                                                            1));
        row.additive = clip.additive;
        row.additive_only = clip.additive && !clip.has_non_additive;
        row.looping = clip.looping;
        row.own = own;
        row.frames = clip.frames;
        row.duration = clip.duration;
        row.name = clip.name;
        row.owner = owner;
        row.path = clip.path;
        row.haystack = lowered(clip.name + " " + owner + " " + clip.stem);
        rows.push_back(std::move(row));
    }
}

bool sample_positions(const Prepared& prepared, const rig::Skeleton& base, double time_s,
                      bool loop, bool in_place, std::vector<rig::BoneTransform>& scratch,
                      std::vector<float>& out) noexcept {
    try {
        if (!prepared.clip || prepared.binding.track.size() != base.size() || !base.size() ||
            base.parents.size() != base.size() || !std::isfinite(time_s))
            return false;
        scratch.resize(base.size());
        if (!vnmclip::sample_clip(*prepared.clip, prepared.binding, base, time_s, loop, in_place,
                                  scratch.data(), scratch.size()))
            return false;
        // Parents precede children: each local becomes its model transform in
        // place, reading only parents already resolved.
        for (std::size_t bone = 0; bone < scratch.size(); ++bone) {
            const int parent = base.parents[bone];
            if (parent >= 0 && std::size_t(parent) < bone)
                scratch[bone] = rig::concat(scratch[std::size_t(parent)], scratch[bone]);
        }
        out.resize(scratch.size() * 3);
        for (std::size_t bone = 0; bone < scratch.size(); ++bone)
            for (int axis = 0; axis < 3; ++axis)
                out[bone * 3 + std::size_t(axis)] = scratch[bone].position[axis];
        return true;
    } catch (...) {
        return false;
    }
}

std::filesystem::path game_vpk() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH * 2]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, DWORD(std::size(buffer)));
    if (!length || length >= std::size(buffer))
        return {};
    // <install>/game/bin/win64/deadlock.exe -> <install>/game/citadel/pak01_dir.vpk
    const std::filesystem::path exe(buffer);
    const auto game = exe.parent_path().parent_path().parent_path();
    auto vpk = game / L"citadel" / L"pak01_dir.vpk";
    std::error_code ec;
    if (std::filesystem::is_regular_file(vpk, ec))
        return vpk;
#endif
    return {};
}

void configure(const std::filesystem::path& vpk, const std::filesystem::path& cache_dir) {
    worker().configure(vpk, cache_dir);
}

std::shared_ptr<const ClipCatalog> catalog(const std::string& model, bool shared,
                                           const std::string& vpk_hint) {
    return worker().catalog(model, shared, vpk_hint);
}

State prepared(const std::shared_ptr<const Shape>& shape, std::uint32_t id,
               std::shared_ptr<const Prepared>& out) {
    return worker().prepared(shape, id, out);
}

State constraints(const std::shared_ptr<const Shape>& shape,
                  std::shared_ptr<const rig::ConstraintRig>& out,
                  std::shared_ptr<const rig::ClothFeModel>* cloth) {
    return worker().constraints(shape, out, cloth);
}

State mesh_groups(const std::string& model, std::shared_ptr<const rig::MeshGroups>& out) {
    return worker().mesh_groups(model, out);
}

State fx_size_spec(const std::string& vpcf_path, std::shared_ptr<const stage_fx::SizeSpec>& out) {
    return worker().fx_size_spec(vpcf_path, out);
}

std::shared_ptr<const rig::ConstraintRig> bind_model_constraints(const rig::ConstraintList& list,
                                                                 const rig::Skeleton& bind) {
    rig::ConstraintList copy = list;
    rig::add_fallback_twists(bind, copy);
    return std::make_shared<const rig::ConstraintRig>(rig::bind_constraints(copy, bind));
}

MotionMeta motion_meta(std::uint32_t clip_id) {
    return worker().motion_info(clip_id);
}

int root_motion_state(std::uint32_t clip_id) {
    return worker().root_motion(clip_id);
}

int seamless_state(std::uint32_t clip_id) {
    return worker().seamless(clip_id);
}

bool wait_idle(int timeout_ms) { return worker().wait_idle(timeout_ms); }

void stop() noexcept { worker().stop(); }

}  // namespace dolly::clip_service
