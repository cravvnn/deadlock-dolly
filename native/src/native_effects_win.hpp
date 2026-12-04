// Included after the bridge's checked-memory helpers. Exact supplied tier0
// fingerprints gate these private ABI calls; never fall back to guessed slots.
constexpr char kTier0Hash[] = "b4300eb0abfe73e1e877516ab6b8bdd1a1bdb4ffc47c7515a349d0623b852f69";
constexpr char kUpdatedTier0Hash[] =
    "b3192eac3cb8c54ac3f9c7aaf7c725ddfcc2dc46d99ba13d16177b6ebf736ebc";
constexpr char kSeptemberTier0Hash[] =
    "493bf3ca610bac0eec1369d19aa67f4c279c6ae1c8f1243b3bad0974c6a8db82";
constexpr char kBuild6726Tier0Hash[] =
    "6793cc7306ff40283ba038a784fe96f99f6d38f93c825571ee93ab6b9d9d5332";
constexpr char kBuild6779Tier0Hash[] =
    "784e692b1391809ba31c8fd8fddc121ad1950c36241411d198c2f1cbbb2c2eb6";
constexpr char kBuild6782Tier0Hash[] =
    "5c9fc2b512afeb3b523c3e2093102300e28119035b32b6a12f12bdab38a3f17d";
constexpr char kBuild6793Tier0Hash[] =
    "ec99a83124781f051cfdc74f536a6462d92cb1fb5d3b7053fe7d1427fa01d45b";
constexpr char kBuild6801Tier0Hash[] =
    "666c9022739190d571a67161646d1a55511e130b62c3a93f8c95b47beaede433";
constexpr char kBuild6853Tier0Hash[] = "3eb86a30eba4e33140232a536555ae846cdba1ba45068635f3b6b33c49c10313";
constexpr std::uintptr_t kCvarTable = 0x3106e8, kCvarSet = 0x20ec60;
std::uintptr_t gTier0 = 0, gCvar = 0;
bool gExtendedCvarSupported = false;
// Set once from the exact reviewed tier0 layout. The Season-2 runtime enum is
// not inferred from the live setter address, so a later tier0 relocation cannot
// silently typeshift every effect or relief cvar.
bool gCvarSeason2Types = false;
struct CvarRef {
    std::uint64_t id = 0xffffffff;
    std::uintptr_t data = 0;
};
static_assert(sizeof(CvarRef) == 16, "Verified tier0 ConVarRefAbstract layout");
using FindCvarFn = void*(__fastcall*)(void*, std::uint64_t*, const char*, int);
using CvarDataFn = std::uintptr_t(__fastcall*)(void*, std::uint64_t);
using SetCvarFn = void(__fastcall*)(CvarRef*, int, const void*, void*, void*);
FindCvarFn gFindCvar = nullptr;
CvarDataFn gGetCvarData = nullptr;
SetCvarFn gSetCvar = nullptr;

// CVValue_t type 13 is a contiguous float32 Vector4 in the updated tier0
// build. The older scalar profile does not opt into vector writes. All four lanes are passed through SetValueInternal in one call.
using EffectValue = std::array<double, 4>;
// References, per-user/server-controlled vars and callback reentry.
constexpr std::uint64_t kBlockedCvarFlags = (1ull << 2) | (1ull << 9) | (1ull << 10) |
                                            (1ull << 13) | (1ull << 15) | (1ull << 18) |
                                            (1ull << 22);
// Diagnostics are written only on a refused path, so the compare-only frame
// path pays nothing for them.
inline void effect_detail(char* out, std::size_t size, const char* name,
                          const char* reason) noexcept {
    if (out && size)
        std::snprintf(out, size, "%s: %s", name, reason);
}
inline void effect_detail_type(char* out, std::size_t size, const char* name, unsigned actual,
                               unsigned expected) noexcept {
    if (out && size)
        std::snprintf(out, size, "%s: type %u, expected %u", name, actual, expected);
}
inline void effect_detail_flags(char* out, std::size_t size, const char* name,
                                std::uint64_t flags) noexcept {
    if (out && size)
        std::snprintf(out, size, "%s: blocked flags 0x%llx", name,
                      static_cast<unsigned long long>(flags));
}
struct EffectBinding {
    CvarRef ref;
    unsigned id = 0;
    EffectValue restore{};
    bool check(char* detail = nullptr, std::size_t size = 0) const noexcept {
        if (id >= kEffects.size()) {
            if (detail && size)
                std::snprintf(detail, size, "effect id %u is out of range", id);
            return false;
        }
        const auto& spec = kEffects[id];
        if (id >= 7 && !gExtendedCvarSupported) {
            effect_detail(detail, size, spec.name, "extended cvar profile is unsupported");
            return false;
        }
        std::uint16_t type = 0;
        std::uint64_t flags = 0;
        std::uintptr_t name = 0;
        char text[96]{};
        const auto length = std::strlen(spec.name) + 1;
        if (!read_value(ref.data, name)) {
            effect_detail(detail, size, spec.name, "cvar metadata is unreadable");
            return false;
        }
        if (!read_memory(name, text, length)) {
            effect_detail(detail, size, spec.name, "cvar name is unreadable");
            return false;
        }
        if (std::strcmp(text, spec.name)) {
            effect_detail(detail, size, spec.name, "name mismatch");
            return false;
        }
        if (!read_value(ref.data + 0x28, type)) {
            effect_detail(detail, size, spec.name, "cvar type is unreadable");
            return false;
        }
        const unsigned expected = effect_cvar_type(spec.type, gCvarSeason2Types);
        if (type != expected) {
            effect_detail_type(detail, size, spec.name, type, expected);
            return false;
        }
        if (!read_value(ref.data + 0x30, flags)) {
            effect_detail(detail, size, spec.name, "cvar flags are unreadable");
            return false;
        }
        if (flags & kBlockedCvarFlags) {
            effect_detail_flags(detail, size, spec.name, flags);
            return false;
        }
        return true;
    }
    bool read(EffectValue& value, char* detail = nullptr, std::size_t size = 0) const noexcept {
        if (!check(detail, size))
            return false;
        const auto& spec = kEffects[id];
        value = {};
        if (spec.type == 0) {
            unsigned char v = 0;
            if (!read_value(ref.data + 0x58, v) || v > 1) {
                effect_detail(detail, size, spec.name, "boolean value is unreadable");
                return false;
            }
            value[0] = v;
        } else if (spec.type == 3) {
            std::int32_t v = 0;
            if (!read_value(ref.data + 0x58, v)) {
                effect_detail(detail, size, spec.name, "integer value is unreadable");
                return false;
            }
            value[0] = v;
        } else {
            std::array<float, 4> v{};
            if (!read_memory(ref.data + 0x58, v.data(), spec.components * sizeof(float))) {
                effect_detail(detail, size, spec.name, "floating value is unreadable");
                return false;
            }
            for (unsigned i = 0; i < spec.components; ++i)
                value[i] = v[i];
        }
        for (unsigned i = 0; i < spec.components; ++i)
            if (!std::isfinite(value[i])) {
                effect_detail(detail, size, spec.name, "non-finite value");
                return false;
            }
        return true;
    }
    bool read(double& value, char* detail = nullptr, std::size_t size = 0) const noexcept {
        if (id >= kEffects.size() || kEffects[id].components != 1)
            return false;
        EffectValue result{};
        if (!read(result, detail, size))
            return false;
        value = result[0];
        return true;
    }
    bool write(const EffectValue& value) noexcept {
        EffectValue previous{};
        if (!gSetCvar || !read(previous))
            return false;
        alignas(16) unsigned char typed[16]{};
        EffectValue expected{};
        for (unsigned i = 0; i < kEffects[id].components; ++i) {
            if (!std::isfinite(value[i]))
                return false;
            if (kEffects[id].type == 0) {
                if (value[i] != 0 && value[i] != 1)
                    return false;
                typed[0] = static_cast<unsigned char>(value[i]);
                expected[i] = value[i];
            } else if (kEffects[id].type == 3) {
                if (value[i] != std::floor(value[i]) || value[i] < INT32_MIN ||
                    value[i] > INT32_MAX)
                    return false;
                auto v = static_cast<std::int32_t>(value[i]);
                std::memcpy(typed, &v, 4);
                expected[i] = v;
            } else {
                float v = static_cast<float>(value[i]);
                if (!std::isfinite(v))
                    return false;
                std::memcpy(typed + 4 * i, &v, 4);
                expected[i] = v;
            }
        }
        if (previous == expected)
            return true;
        // Preserves native filter/change callbacks, clamping and change count.
        // A vector update is one typed setter call, never four console deliveries.
        gSetCvar(&ref, 0, typed, reinterpret_cast<void*>(ref.data + 0x58), nullptr);
        EffectValue actual{};
        return read(actual) && actual == expected;
    }
};
struct NativeEffectState {
    std::shared_ptr<const NativeShot> shot;
    std::array<EffectBinding, kEffects.size()> bindings{};
    unsigned count = 0, error = 0;
    std::uint64_t frames = 0;
    double phase = 0;
    // Rack focus (cinema::RackFocusFilter): a focus distance in inches that
    // replaces the Citadel focus distance on frames where Citadel DOF is on;
    // below 1 leaves the authored distance in charge. Set by the playback
    // owner right before apply().
    double focus_override = -1;
    // Exact refused cvar/reason for the editor's fault message. Empty on the
    // frames that applied normally.
    char detail[192]{};
    bool restore() noexcept {
        detail[0] = '\0';
        bool okay = true;
        for (unsigned i = 0; i < count; ++i) {
            if (bindings[i].write(bindings[i].restore))
                continue;
            if (!detail[0]) {
                std::snprintf(detail, sizeof(detail), "%s: restore failed",
                              kEffects[bindings[i].id].name);
            }
            okay = false;
        }
        if (okay) {
            count = 0;
            shot.reset();
            focus_override = -1;
            error = 0;
        } else
            error = 3;
        return okay;
    }
    bool ensure_focus_binding(std::array<EffectBinding, kEffects.size()>& table,
                              unsigned& table_count) noexcept {
        for (unsigned i = 0; i < table_count; ++i)
            if (table[i].id == 1)
                return true;
        if (table_count >= table.size() || !gCvar || !gFindCvar || !gGetCvarData) {
            std::snprintf(detail, sizeof(detail), "%s: cannot bind rack-focus distance",
                          kEffects[1].name);
            error = 1;
            return false;
        }
        auto& b = table[table_count];
        b.id = 1;
        gFindCvar(reinterpret_cast<void*>(gCvar), &b.ref.id, kEffects[1].name, 0);
        if ((b.ref.id & 0xffff) == 0xffff) {
            std::snprintf(detail, sizeof(detail), "%s: cvar not registered", kEffects[1].name);
            error = 1;
            return false;
        }
        b.ref.data = gGetCvarData(reinterpret_cast<void*>(gCvar), b.ref.id);
        if (!b.read(b.restore, detail, sizeof(detail))) {
            if (!detail[0])
                std::snprintf(detail, sizeof(detail), "%s: cvar value is unreadable",
                              kEffects[1].name);
            error = 1;
            return false;
        }
        ++table_count;
        return true;
    }
    bool apply(const std::shared_ptr<const NativeShot>& next, double at) noexcept {
        detail[0] = '\0';
        if (next != shot) {
            if (!restore())
                return false;
            if (!next || next->effects.empty())
                return true;
            if (!gCvar || !gFindCvar || !gGetCvarData || !gSetCvar) {
                std::snprintf(detail, sizeof(detail), "cvar interface missing");
                error = 1;
                return false;
            }
            std::array<EffectBinding, kEffects.size()> candidate{};
            unsigned candidate_count = 0;
            // Resolve and read every full original before mutating any setting.
            for (const auto& track : next->effects) {
                unsigned index = 0;
                for (; index < candidate_count && candidate[index].id != track.id; ++index) {
                }
                if (index == candidate_count) {
                    if (candidate_count >= candidate.size()) {
                        std::snprintf(detail, sizeof(detail), "too many effect tracks");
                        error = 1;
                        return false;
                    }
                    auto& b = candidate[candidate_count++];
                    b.id = track.id;
                    if (b.id >= kEffects.size()) {
                        std::snprintf(detail, sizeof(detail), "effect id %u is out of range", b.id);
                        error = 1;
                        return false;
                    }
                    gFindCvar(reinterpret_cast<void*>(gCvar), &b.ref.id, kEffects[b.id].name, 0);
                    if ((b.ref.id & 0xffff) == 0xffff) {
                        std::snprintf(detail, sizeof(detail), "%s: cvar not registered",
                                      kEffects[b.id].name);
                        error = 1;
                        return false;
                    }
                    b.ref.data = gGetCvarData(reinterpret_cast<void*>(gCvar), b.ref.id);
                    if (!b.read(b.restore, detail, sizeof(detail))) {
                        if (!detail[0])
                            std::snprintf(detail, sizeof(detail), "%s: cvar value is unreadable",
                                          kEffects[b.id].name);
                        error = 1;
                        return false;
                    }
                }
                if (track.restore_override)
                    candidate[index].restore[track.component] = track.restore;
            }
            // A rack-focus shot drives the Citadel focus distance even when no
            // focus key was authored: bind it (and hold its original) whenever
            // the shot binds the Citadel switch.
            bool citadel_bound = false;
            for (unsigned i = 0; i < candidate_count; ++i)
                citadel_bound |= candidate[i].id == 0;
            if (((next->has_cinema && next->cinema.focus_enabled()) || focus_override >= 1.0) &&
                citadel_bound && !ensure_focus_binding(candidate, candidate_count))
                return false;
            bindings = candidate;
            count = candidate_count;
            shot = next;
            frames = 0;
        }
        if (!count)
            return true;
        std::array<EffectValue, kEffects.size()> values{};
        // A binding without a track (the rack-focus distance) holds its original.
        for (unsigned i = 0; i < count; ++i)
            values[i] = bindings[i].restore;
        for (const auto& track : shot->effects) {
            unsigned index = 0;
            for (; index < count && bindings[index].id != track.id; ++index) {
            }
            if (index == count) {
                std::snprintf(detail, sizeof(detail), "effect track %u is not bound", track.id);
                error = 2;
                return false;
            }
            if (!track.evaluate(at, values[index][track.component])) {
                std::snprintf(detail, sizeof(detail), "%s: curve evaluation failed",
                              kEffects[bindings[index].id].name);
                error = 2;
                return false;
            }
        }
        bool citadel = false, range_override = true;
        unsigned range_index = count;
        for (unsigned i = 0; i < count; ++i) {
            if (bindings[i].id == 0)
                citadel = values[i][0] != 0;
            else if (bindings[i].id == 7)
                range_override = values[i][0] != 0;
            else if (bindings[i].id == 8)
                range_index = i;
        }
        if (range_index < count)
            values[range_index] =
                effective_dof_ranges(values[range_index], citadel, range_override);
        if (citadel && focus_override >= 1.0 && std::isfinite(focus_override)) {
            const unsigned prior = count;
            if (!ensure_focus_binding(bindings, count))
                return false;
            if (count > prior)
                values[prior] = bindings[prior].restore;
            for (unsigned i = 0; i < count; ++i)
                if (bindings[i].id == 1)
                    values[i][0] = std::min(focus_override, kEffects[1].maximum);
        }
        for (unsigned i = 0; i < count; ++i)
            if (!bindings[i].write(values[i])) {
                std::snprintf(detail, sizeof(detail), "%s: write failed or clamped",
                              kEffects[bindings[i].id].name);
                error = 2;
                return false;
            }
        phase = at;
        ++frames;
        error = 0;
        return true;
    }
};
NativeEffectState gEffects;
// One reviewed tier0 cvar layout. A definitions entry may add another accepted
// tier0 identity that reuses a published layout, but a compiled layout always
// wins for a compiled identity.
struct CvarLayout {
    std::uintptr_t table = 0;
    std::uintptr_t setter = 0;
    std::uintptr_t find = 0;
    std::uintptr_t data = 0;
    unsigned data_slot = 0;
    bool extended = false;
    // Season 2 moved every nonzero CVValue_t type by two. Selected only from
    // this reviewed layout, never inferred from the live setter pointer.
    bool season2_types = false;
};

static bool resolve_cvar_layout(HMODULE tier0, CvarLayout& layout) {
    // Builds 6897 and 6866 share the reviewed CCvar table, lookup, data and setter RVAs.
    if (module_matches(tier0, "d6c5b1b7bde73d50c622689203f45d966bef05d0ad7641b520a5233c71ec1b1e", 0x3fa000) ||
        module_matches(tier0, "695535d80ee3904159f84633e3afcbaae65426ba9748f9f2fd38a16e83422ca7", 0x3fa000)) {
        layout.table = 0x313208; layout.setter = 0x20fd10;
        layout.find = 0x6c710; layout.data = 0x6c650;
        layout.data_slot = 41; layout.extended = true;
        layout.season2_types = true;
        return true;
    }
    // Build 6864 keeps the reviewed 6861 table, setter, lookup and data RVAs.
    if (module_matches(tier0, "112d97c1380cff76a80d28eb8c2259fa2006113835b82e62ff948a6b26f0014c", 0x3fa000) ||
        module_matches(tier0, "29eae7e1e78245c64da8cb8ee7102df05cfc9c0c3181105d65c547f66e48bdf2", 0x3fa000)) {
        layout.table = 0x313208; layout.setter = 0x20fe50;
        layout.find = 0x6c710; layout.data = 0x6c650;
        layout.data_slot = 41; layout.extended = true;
        layout.season2_types = true;
        return true;
    }
    if (module_matches(tier0, kBuild6853Tier0Hash, 0x402000)) {
        layout.table = 0x313208; layout.setter = 0x20ffa0;
        layout.find = 0x6c6b0; layout.data = 0x6c5f0;
        layout.data_slot = 41; layout.extended = true;
        layout.season2_types = true;
        return true;
    }
    const bool build6801 = module_matches(tier0, kBuild6801Tier0Hash, 0x401000);
    const bool current_setter = build6801 || module_matches(tier0, kBuild6779Tier0Hash, 0x401000) ||
    module_matches(tier0, kBuild6793Tier0Hash, 0x401000) ||
                                module_matches(tier0, kBuild6782Tier0Hash, 0x401000);
    const bool september = current_setter || module_matches(tier0, kSeptemberTier0Hash, 0x401000) ||
                           module_matches(tier0, kBuild6726Tier0Hash, 0x401000);
    if (september || module_matches(tier0, kTier0Hash, 0x400000) ||
        module_matches(tier0, kUpdatedTier0Hash, 0x400000)) {
        layout.table = september ? 0x313208u : kCvarTable;
        layout.setter = build6801 ? 0x20fea0u
                        : current_setter ? 0x20fe80u
                                         : (september ? 0x20fd40u : kCvarSet);
        layout.find = september ? 0x6c6b0u : 0x6bef0u;
        layout.data = september ? 0x6c5f0u : 0x6be30u;
        layout.data_slot = september ? 41 : 43;
        layout.extended = september || module_matches(tier0, kUpdatedTier0Hash, 0x400000);
        layout.season2_types = false;
        return true;
    }
    if (!gRemoteDefinitions.loaded)
        return false;
    for (std::size_t i = 0; i < gRemoteDefinitions.tier0_count; ++i) {
        const auto& profile = gRemoteDefinitions.tier0[i];
        if (!module_matches(tier0, profile.sha256, profile.image_size))
            continue;
        const auto* found = dolly_remote::detail::cvar_layout(gRemoteDefinitions, profile.layout);
        if (!found)
            return false;
        layout.table = found->table;
        layout.setter = found->setter;
        layout.find = found->find;
        layout.data = found->data;
        layout.data_slot = found->data_slot;
        layout.extended = found->extended;
        layout.season2_types = found->season2_types;
        return true;
    }
    return false;
}

static bool init_cvar_interface() {
    // No earlier layout may leak into a retry or a failed verification.
    gCvarSeason2Types = false;
    auto tier0 = GetModuleHandleW(L"tier0.dll");
    CvarLayout layout;
    if (!resolve_cvar_layout(tier0, layout))
        return false;
    gExtendedCvarSupported = layout.extended;
    gTier0 = reinterpret_cast<std::uintptr_t>(tier0);
    auto factory = reinterpret_cast<Factory>(GetProcAddress(tier0, "CreateInterface"));
    if (!factory)
        return false;
    gCvar = reinterpret_cast<std::uintptr_t>(factory("VEngineCvar007", nullptr));
    std::uintptr_t table = 0, find = 0, data = 0;
    // The interface name did not change, but GetConVarData moved from slot 43
    // to 41. Select only by exact reviewed module identity, then verify slots.
    if (!read_value(gCvar, table) || table != gTier0 + layout.table ||
        !read_value(table + 11 * 8, find) || find != gTier0 + layout.find ||
        !read_value(table + layout.data_slot * 8, data) ||
        data != gTier0 + layout.data)
        return false;
    const unsigned char expected[] = {0x4c, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x4c,
                                      0x24, 0x08, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41};
    unsigned char actual[sizeof(expected)]{};
    if (!read_memory(gTier0 + layout.setter, actual, sizeof(actual)) ||
        std::memcmp(actual, expected, sizeof(actual)))
        return false;
    gFindCvar = reinterpret_cast<FindCvarFn>(find);
    gGetCvarData = reinterpret_cast<CvarDataFn>(data);
    gSetCvar = reinterpret_cast<SetCvarFn>(gTier0 + layout.setter);
    gCvarSeason2Types = layout.season2_types;
    return true;
}
