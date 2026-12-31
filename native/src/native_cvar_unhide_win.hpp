#pragma once
// Built-in native ConVar/ConCommand unhider inside DollyNative.dll.
//
// Included from bridge_win.cpp after native_effects_win.hpp inside the
// anonymous namespace (dolly_cvar_unhide_wire.hpp is included at file scope
// in bridge_win.cpp so ::dolly is never shadowed).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

static constexpr std::uint64_t kCvarUnhideFlagMask =
    (1ull << 1) | (1ull << 4) | (1ull << 32);  // 0x100000012ULL

static std::atomic<bool> gDirectServerMode{false};
static std::atomic<bool> gLegacyUnlockerLoaded{false};
static std::atomic<std::uint32_t> gUnhideAckSeq{0};
static std::atomic<std::uint32_t> gUnhideCvarsTotal{0};
static std::atomic<std::uint32_t> gUnhideCmdsTotal{0};
static std::atomic<std::uint32_t> gUnhideLastTotalCvars{0};
static std::atomic<std::uint32_t> gUnhideLastTotalCmds{0};
static std::atomic<std::uint32_t> gUnhideSweeps{0};
static std::atomic<std::uint32_t> gUnhideError{0};

struct CvarUnhideCounts {
    std::uint32_t cvars_cleared = 0;
    std::uint32_t cmds_cleared = 0;
    std::uint32_t total_cvars = 0;
    std::uint32_t total_cmds = 0;
    bool ok = false;
};

static bool cvar_name_looks_valid(std::uintptr_t name_ptr) noexcept {
    if (name_ptr < 0x10000ull || name_ptr > 0x00007fffffffffffull)
        return false;
    const auto* p = reinterpret_cast<const unsigned char*>(name_ptr);
    if (p[0] < 0x21u || p[0] > 0x7eu)
        return false;
    for (std::size_t i = 1; i < 96; ++i) {
        const unsigned char c = p[i];
        if (c == 0)
            return true;
        if (c < 0x20u || c > 0x7eu)
            return false;
    }
    return false;
}

static bool seh_unhide_cvar_lists(std::uintptr_t cvar_obj, bool extended_layout,
                                  CvarUnhideCounts& out) noexcept {
    out = {};
    if (!cvar_obj || cvar_obj < 0x10000ull || !extended_layout)
        return false;
    __try {
        const auto* base = reinterpret_cast<const unsigned char*>(cvar_obj);

        // Reviewed Source 2 CCvar ConVar CUtlLinkedList<ConVarData*, uint16> at +0x48:
        // +0x48 total elements, +0x4a capacity (& 0x7fff), +0x50 16-byte nodes
        // (+0x00 ConVarData*, +0x08 uint16 prev, +0x0a uint16 next).
        std::uint16_t cv_total = 0, cv_cap_raw = 0;
        const unsigned char* cv_mem = nullptr;
        std::memcpy(&cv_total, base + 0x48, sizeof(cv_total));
        std::memcpy(&cv_cap_raw, base + 0x4a, sizeof(cv_cap_raw));
        std::memcpy(&cv_mem, base + 0x50, sizeof(cv_mem));
        const std::uint16_t cv_cap = static_cast<std::uint16_t>(cv_cap_raw & 0x7fffu);
        if (cv_total == 0 || cv_cap == 0 || cv_total > cv_cap || cv_total > 32767u ||
            reinterpret_cast<std::uintptr_t>(cv_mem) < 0x10000ull) {
            return false;
        }
        for (std::uint16_t idx = 0; idx < cv_total; ++idx) {
            const unsigned char* node = cv_mem + static_cast<std::size_t>(idx) * 16u;
            std::uint16_t prev = 0, next = 0;
            std::memcpy(&prev, node + 8u, sizeof(prev));
            std::memcpy(&next, node + 10u, sizeof(next));
            if (prev == idx && next != idx)
                continue;  // free-list slot
            std::uintptr_t data_ptr = 0;
            std::memcpy(&data_ptr, node, sizeof(data_ptr));
            if (data_ptr < 0x10000ull || data_ptr == 0xffffffffull ||
                data_ptr > 0x00007fffffffffffull)
                continue;
            std::uintptr_t name_ptr = 0;
            std::memcpy(&name_ptr, reinterpret_cast<const void*>(data_ptr), sizeof(name_ptr));
            if (!cvar_name_looks_valid(name_ptr))
                continue;
            ++out.total_cvars;
            auto* flags_ptr = reinterpret_cast<volatile LONG64*>(data_ptr + 0x30u);
            const std::uint64_t before = static_cast<std::uint64_t>(*flags_ptr);
            if (before & kCvarUnhideFlagMask) {
                InterlockedAnd64(flags_ptr, static_cast<LONG64>(~kCvarUnhideFlagMask));
                ++out.cvars_cleared;
            }
        }

        // Reviewed Source 2 CCvar ConCommand CUtlLinkedList<ConCommandData, uint16> at +0x100:
        // +0x100 total elements, +0x102 capacity (& 0x7fff), +0x108 0x38-byte inline nodes
        // (+0x00 const char* name, +0x10 uint64 flags, +0x30 uint16 prev, +0x32 uint16 next).
        std::uint16_t cmd_total = 0, cmd_cap_raw = 0;
        unsigned char* cmd_mem = nullptr;
        std::memcpy(&cmd_total, base + 0x100, sizeof(cmd_total));
        std::memcpy(&cmd_cap_raw, base + 0x102, sizeof(cmd_cap_raw));
        std::memcpy(&cmd_mem, base + 0x108, sizeof(cmd_mem));
        const std::uint16_t cmd_cap = static_cast<std::uint16_t>(cmd_cap_raw & 0x7fffu);
        if (cmd_total > 0 && cmd_cap > 0 && cmd_total <= cmd_cap && cmd_total <= 32767u &&
            reinterpret_cast<std::uintptr_t>(cmd_mem) >= 0x10000ull) {
            for (std::uint16_t idx = 0; idx < cmd_total; ++idx) {
                unsigned char* node = cmd_mem + static_cast<std::size_t>(idx) * 0x38u;
                std::uint16_t prev = 0, next = 0;
                std::memcpy(&prev, node + 0x30u, sizeof(prev));
                std::memcpy(&next, node + 0x32u, sizeof(next));
                if (prev == idx && next != idx)
                    continue;  // free-list slot
                std::uintptr_t name_ptr = 0;
                std::memcpy(&name_ptr, node, sizeof(name_ptr));
                if (!cvar_name_looks_valid(name_ptr))
                    continue;
                ++out.total_cmds;
                auto* flags_ptr = reinterpret_cast<volatile LONG64*>(node + 0x10u);
                const std::uint64_t before = static_cast<std::uint64_t>(*flags_ptr);
                if (before & kCvarUnhideFlagMask) {
                    InterlockedAnd64(flags_ptr, static_cast<LONG64>(~kCvarUnhideFlagMask));
                    ++out.cmds_cleared;
                }
            }
        }
        out.ok = out.total_cvars > 0;
        return out.ok;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out = {};
        return false;
    }
}

static std::uintptr_t native_find_cvar_data_by_name(const char* name) noexcept {
    if (!name || !*name || !gCvar || !gFindCvar || !gGetCvarData)
        return 0;
    __try {
        std::uint64_t id = 0xffffffffull;
        gFindCvar(reinterpret_cast<void*>(gCvar), &id, name, 0);
        if ((id & 0xffffu) == 0xffffu)
            return 0;
        const std::uintptr_t data = gGetCvarData(reinterpret_cast<void*>(gCvar), id);
        if (data < 0x10000ull || data == 0xffffffffull || data > 0x00007fffffffffffull)
            return 0;
        return data;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static void publish_cvar_unhide_status(unsigned char* memory) noexcept {
    if (!memory)
        return;
    dolly::cvar_unhide_wire::Status st{};
    std::memcpy(st.magic, dolly::cvar_unhide_wire::kStatusMagic, 8);
    st.abi = dolly::cvar_unhide_wire::kAbi;
    std::uint32_t flags = 0;
    if (gUnhideSweeps.load(std::memory_order_acquire) > 0 &&
        gUnhideError.load(std::memory_order_acquire) == 0)
        flags |= dolly::cvar_unhide_wire::kStatusFlagReady;
    if (gDirectServerMode.load(std::memory_order_acquire))
        flags |= dolly::cvar_unhide_wire::kStatusFlagDirectServer;
    if (gLegacyUnlockerLoaded.load(std::memory_order_acquire))
        flags |= dolly::cvar_unhide_wire::kStatusFlagLegacyUnlocker;
    st.flags = flags;
    st.ack_seq = gUnhideAckSeq.load(std::memory_order_acquire);
    st.cvars_unhidden = gUnhideCvarsTotal.load(std::memory_order_acquire);
    st.concommands_unhidden = gUnhideCmdsTotal.load(std::memory_order_acquire);
    st.total_cvars = gUnhideLastTotalCvars.load(std::memory_order_acquire);
    st.total_concommands = gUnhideLastTotalCmds.load(std::memory_order_acquire);
    st.sweeps = gUnhideSweeps.load(std::memory_order_acquire);
    st.error = gUnhideError.load(std::memory_order_acquire);
    publish_seqlocked(memory + dolly::cvar_unhide_wire::kStatusOffset, st);
}

static bool run_native_cvar_unhide_sweep(unsigned char* memory, std::uint32_t ack_seq) noexcept {
    CvarUnhideCounts counts{};
    const bool ok = seh_unhide_cvar_lists(gCvar, gExtendedCvarSupported, counts);
    if (ok) {
        gUnhideCvarsTotal.fetch_add(counts.cvars_cleared, std::memory_order_relaxed);
        gUnhideCmdsTotal.fetch_add(counts.cmds_cleared, std::memory_order_relaxed);
        gUnhideLastTotalCvars.store(counts.total_cvars, std::memory_order_release);
        gUnhideLastTotalCmds.store(counts.total_cmds, std::memory_order_release);
        gUnhideSweeps.fetch_add(1, std::memory_order_release);
        gUnhideError.store(0, std::memory_order_release);
    } else {
        gUnhideError.store(1, std::memory_order_release);
    }
    if (ack_seq != 0)
        gUnhideAckSeq.store(ack_seq, std::memory_order_release);
    publish_cvar_unhide_status(memory);
    return ok;
}

static void poll_native_cvar_unhide_request(unsigned char* memory) noexcept {
    if (!memory || !gCvar)
        return;
    dolly::cvar_unhide_wire::Request req{};
    std::memcpy(&req, memory + dolly::cvar_unhide_wire::kRequestOffset, sizeof(req));
    if (std::memcmp(req.magic, dolly::cvar_unhide_wire::kRequestMagic, 8) != 0)
        return;
    if (req.request_seq == 0 || req.request_seq == gUnhideAckSeq.load(std::memory_order_acquire))
        return;
    run_native_cvar_unhide_sweep(memory, req.request_seq);
}
