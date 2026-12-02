#pragma once
#include <cstdint>

namespace dolly {
// Suppressing a whole draw is only safe for one identified instance. A batch
// can contain other players, so leave it untouched rather than guessing.
inline bool hide_instance_index(unsigned instances, unsigned stride, unsigned base,
                                std::uint64_t element, unsigned first, unsigned limit,
                                unsigned& index) noexcept {
    if (instances != 1 || stride != 4 || element > 0xffffffffULL)
        return false;
    const std::uint64_t offset = std::uint64_t(base) + element + std::uint64_t(first) * 4;
    if (offset > 0xffffffffULL || offset % 4 || offset / 4 >= limit)
        return false;
    index = unsigned(offset / 4);
    return true;
}

inline bool hide_owner_matches(std::uint64_t entry, std::uint32_t target,
                               std::uint64_t frame) noexcept {
    const auto tag = std::uint32_t(entry >> 32);
    const auto now = std::uint32_t(frame);
    return target && std::uint32_t(entry) == target &&
           (tag == now || std::uint32_t(tag + 1) == now);
}
// A fingerprint of the 32-byte CPU instance record a producer wrote for one
// instance slot. Never 0, so 0 can mean "not recorded".
inline std::uint64_t hide_record_fingerprint(const std::uint32_t* record) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    for (unsigned i = 0; i < 8; ++i) {
        hash ^= record[i];
        hash *= 1099511628211ull;
    }
    return hash | 1u;
}

// Stage hiding (the local hero behind the stage camera) persists for the whole
// session, so a skip needs more than an owner and a frame tag. Source 2 recycles
// instance slots between passes and frames, and decals, translucents and other
// draws whose producers Dolly does not hook never overwrite the owner table. A
// slot the hero held on this or the previous frame can then carry a world
// draw such as the Hideout ring glow. The record now in the slot must still be
// the one the hero's producer wrote; a different record is a recycled slot and
// is drawn. When either side could not be read the owner match decides alone.
inline bool stage_hide_matches(std::uint64_t entry, std::uint32_t stage, std::uint64_t frame,
                               std::uint64_t stored_record, bool live_readable,
                               std::uint64_t live_record) noexcept {
    if (!hide_owner_matches(entry, stage, frame))
        return false;
    if (!stored_record || !live_readable)
        return true;
    return stored_record == live_record;
}
} // namespace dolly
