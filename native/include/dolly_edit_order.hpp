#pragma once
// Shared monotonic EditOrder::Clock for unified 1-step cross-dock timeline undo.
// Adapted from MIT-licensed SourceMVM (Copyright (c) 2026 Wockstajit, PR #243
// EditOrderMath.h) for Deadlock Dolly's Camera, Curve, Anim, Cut, Film, and Map
// edit domains.
#include <cstdint>

namespace dolly::edit_order {

// Bitmask of independent undo stacks that participated in a single user step.
enum DomainMask : std::uint32_t {
    kNone = 0u,
    kCamera = 1u << 0,
    kAnim = 1u << 1,
    kStage = 1u << 2,
    kFilm = 1u << 3,
    kMap = 1u << 4,
};

// Monotonic stamp clock shared across every editor stack. An open transaction
// group (`begin_group` .. `end_group`) stamps every participating stack with
// the exact same non-zero sequence number so one Ctrl+Z / Ctrl+Y unwinds all
// coupled edits atomically.
struct Clock {
    std::uint64_t next_seq = 1;
    std::uint64_t active_group_seq = 0;
    std::uint32_t group_depth = 0;

    std::uint64_t stamp() noexcept {
        if (group_depth > 0 && active_group_seq != 0)
            return active_group_seq;
        return next_seq++;
    }

    std::uint64_t begin_group() noexcept {
        if (group_depth == 0)
            active_group_seq = next_seq++;
        ++group_depth;
        return active_group_seq;
    }

    void end_group() noexcept {
        if (group_depth > 0) {
            --group_depth;
            if (group_depth == 0)
                active_group_seq = 0;
        }
    }

    void reset() noexcept {
        next_seq = 1;
        active_group_seq = 0;
        group_depth = 0;
    }
};

// Given the latest undo stamp from each stack (0 = stack empty), returns the
// bitmask of stacks tied at the highest stamp (to be undone together in 1 step).
inline std::uint32_t pick_undo_domains(std::uint64_t camera_seq, std::uint64_t anim_seq,
                                       std::uint64_t stage_seq, std::uint64_t film_seq,
                                       std::uint64_t map_seq) noexcept {
    std::uint64_t best = 0;
    const std::uint64_t seqs[5]{camera_seq, anim_seq, stage_seq, film_seq, map_seq};
    for (std::uint64_t s : seqs)
        if (s > best)
            best = s;
    if (best == 0)
        return kNone;
    std::uint32_t mask = kNone;
    if (camera_seq == best) mask |= kCamera;
    if (anim_seq == best) mask |= kAnim;
    if (stage_seq == best) mask |= kStage;
    if (film_seq == best) mask |= kFilm;
    if (map_seq == best) mask |= kMap;
    return mask;
}

// Given the next redo stamp from each stack (0 = redo empty), returns the
// bitmask of stacks tied at the lowest non-zero stamp (to be redone together).
inline std::uint32_t pick_redo_domains(std::uint64_t camera_seq, std::uint64_t anim_seq,
                                       std::uint64_t stage_seq, std::uint64_t film_seq,
                                       std::uint64_t map_seq) noexcept {
    std::uint64_t best = 0;
    const std::uint64_t seqs[5]{camera_seq, anim_seq, stage_seq, film_seq, map_seq};
    for (std::uint64_t s : seqs)
        if (s != 0 && (best == 0 || s < best))
            best = s;
    if (best == 0)
        return kNone;
    std::uint32_t mask = kNone;
    if (camera_seq == best) mask |= kCamera;
    if (anim_seq == best) mask |= kAnim;
    if (stage_seq == best) mask |= kStage;
    if (film_seq == best) mask |= kFilm;
    if (map_seq == best) mask |= kMap;
    return mask;
}

// Playback-stable timeline scroll (`FollowPlayback`, MIT SourceMVM PR #243):
// only pages the horizontal window [view_t0, view_t1] when the playhead was
// inside the window on the previous frame and just ran off its edge.
struct PlaybackScrollState {
    double last_playhead = -1.0;

    bool update(bool playing, double playhead, double duration, double& view_t0,
                double& view_t1) noexcept {
        const double span = view_t1 - view_t0;
        const bool had_last = last_playhead >= 0.0;
        const bool was_inside =
            had_last && last_playhead >= view_t0 - 1e-6 && last_playhead <= view_t1 + 1e-6;
        last_playhead = playhead;
        if (!playing || !was_inside || span <= 1e-6 || duration <= span)
            return false;
        if (playhead >= view_t0 && playhead <= view_t1)
            return false;
        double next_t0 = playhead - span * 0.12;
        if (next_t0 < 0.0)
            next_t0 = 0.0;
        if (next_t0 + span > duration)
            next_t0 = duration - span;
        if (next_t0 < 0.0)
            next_t0 = 0.0;
        view_t0 = next_t0;
        view_t1 = next_t0 + span;
        return true;
    }

    void reset() noexcept { last_playhead = -1.0; }
};

} // namespace dolly::edit_order
