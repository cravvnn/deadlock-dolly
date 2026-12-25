#include "dolly_render_queue_wire.hpp"

#include <cstring>
#include <iostream>

namespace {

int fail(const char* msg) {
    std::cerr << "FAIL: " << msg << "\n";
    return 1;
}

}  // namespace

int main() {
    using namespace render_queue_wire;
    Wire w{};
    std::memcpy(w.magic, kMagic, sizeof(kMagic));
    w.sequence = 2u;
    w.abi = kAbi;
    w.queue_state = kStateRunning;
    w.flags = kFlagCanPause | kFlagCanSkip | kFlagCanCancel;
    w.total_count = 3u;
    w.completed_count = 1u;
    w.failed_count = 0u;
    w.skipped_count = 0u;
    w.active_index = 1u;
    w.window_start = 0u;
    w.visible_count = 2u;
    w.active_progress = 0.45f;
    w.eta_seconds = 12.5f;
    w.wal_generation = 7u;
    std::memcpy(w.active_label, "Midtown push", 13);
    std::memcpy(w.status_line, "1/3 done", 9);

    w.rows[0].item_hash = 0x12345678u;
    w.rows[0].state = kItemCompleted;
    w.rows[0].kind = kKindShot;
    w.rows[0].mode = 0u;
    w.rows[0].attempt = 1u;
    w.rows[0].progress_q15 = 32768u;
    std::memcpy(w.rows[0].label, "Intro", 6);
    std::memcpy(w.rows[0].summary, "60fps auto", 11);

    w.rows[1].item_hash = 0x9ABCDEF0u;
    w.rows[1].state = kItemRunning;
    w.rows[1].kind = kKindFilmShot;
    w.rows[1].mode = 1u;
    w.rows[1].attempt = 1u;
    w.rows[1].progress_q15 = 16384u;
    w.rows[1].flags = kRowFlagActive | kRowFlagCanSkip;
    std::memcpy(w.rows[1].label, "Midtown push", 13);

    const auto decoded = decode(w);
    if (!decoded || !decoded->available)
        return fail("valid DLYQUE01 failed to decode");
    if (decoded->queue_state != kStateRunning || decoded->visible_count != 2u ||
        !decoded->can_pause() || decoded->can_start())
        return fail("decoded header mismatch");
    if (decoded->rows[1].item_hash != 0x9ABCDEF0u || decoded->rows[1].mode != 1u)
        return fail("decoded row mismatch");

    // Odd seqlock must reject.
    w.sequence = 3u;
    if (decode(w).has_value())
        return fail("odd sequence accepted");
    w.sequence = 2u;

    // Unknown flags must reject.
    w.flags = 0x100u;
    if (decode(w).has_value())
        return fail("unknown flags accepted");
    w.flags = kFlagCanStart;

    // Out-of-range visible_count must reject.
    w.visible_count = kMaxVisibleRows + 1u;
    if (decode(w).has_value())
        return fail("overflow visible_count accepted");

    std::cout << "render_queue_wire_tests OK\n";
    return 0;
}
