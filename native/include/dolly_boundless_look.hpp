#pragma once
// Boundless RMB mouse-look for the F8 viewport fly and the PiP aim drag.
//
// A held right button turns the camera from relative raw-mouse counts
// (WM_INPUT lLastX / lLastY), so the turn never stops at a monitor edge. While
// the look is engaged the hidden OS cursor is clipped to the game's client
// rect and parked at the press point; on release it is unclipped and put
// back exactly where the user pressed. The OS work happens only on the game's
// window thread (editor_boundless_look_window_tick); the overlay only asks for
// the look and consumes the accumulated counts. Without raw packets the
// cursor is never parked and the overlay falls back to io.MousePos deltas.
//
// Engine-free; unit tested in native/tests/pip_tests.cpp.

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace dolly::boundless_look {

struct Point {
    long x = 0, y = 0;
};
struct Rect {
    long left = 0, top = 0, right = 0, bottom = 0;
    bool empty() const noexcept { return right <= left || bottom <= top; }
};

// What the window thread must do this tick.
struct WindowActions {
    bool clip = false;        // ClipCursor(&clip_rect)
    Rect clip_rect{};
    bool unclip = false;      // ClipCursor(nullptr)
    bool warp = false;        // SetCursorPos(warp_to)
    Point warp_to{};
    bool engaged_now = false; // this tick engaged the look
    bool released_now = false;
};

class Controller {
public:
    static constexpr long kMaxPacket = 2000;    // one raw packet's clamp
    static constexpr long kMaxBacklog = 200000; // bounded backlog between frames

    // Overlay thread: whether the overlay wants the look this frame. Returns
    // true when this call withdrew the look while it is still engaged: the
    // caller must wake the window thread (a posted no-op message) so the
    // cursor unclips now rather than at the next mouse event.
    bool request(bool on) noexcept {
        if (!on) {
            // Serialize withdrawal with tick() so a concurrent engagement
            // cannot miss the wake that unclips the cursor.
            Guard guard(lock_);
            const bool was = wanted_.exchange(false, std::memory_order_acq_rel);
            return was && engaged_.load(std::memory_order_acquire);
        }
        wanted_.store(true, std::memory_order_release);
        return false;
    }
    bool wanted() const noexcept { return wanted_.load(std::memory_order_acquire); }
    bool engaged() const noexcept { return engaged_.load(std::memory_order_acquire); }
    // Whether the cursor is parked (raw deltas drive the look).
    bool parked() const noexcept { return parked_.load(std::memory_order_acquire); }
    Point anchor() const noexcept { return {anchor_x_.load(), anchor_y_.load()}; }

    // Window thread: the screen point of the right-button press. The next
    // engagement anchors (and the release restores) exactly there, even when
    // the overlay only asks for the look a frame after the press.
    void note_press(Point at) noexcept {
        press_x_.store(at.x, std::memory_order_relaxed);
        press_y_.store(at.y, std::memory_order_relaxed);
        press_known_.store(true, std::memory_order_release);
    }
    // Window thread: the right button went up; a stale press never anchors.
    void note_button_up() noexcept { press_known_.store(false, std::memory_order_release); }
    bool press_known() const noexcept { return press_known_.load(std::memory_order_acquire); }

    // Window / input thread: one relative raw-mouse packet. Counted for the
    // raw-availability probe always; accumulated only while engaged. Callers
    // run the window tick first so the packet that engages is never dropped.
    void add_raw(long dx, long dy) noexcept {
        raw_seen_.store(true, std::memory_order_release);
        if (!engaged_.load(std::memory_order_acquire))
            return;
        add(dx_, std::clamp(dx, -kMaxPacket, kMaxPacket));
        add(dy_, std::clamp(dy, -kMaxPacket, kMaxPacket));
        packets_.fetch_add(1, std::memory_order_acq_rel);
    }
    bool raw_seen() const noexcept { return raw_seen_.load(std::memory_order_acquire); }

    // Overlay thread: take the counts accumulated since the last call. True
    // while the look is parked on raw input (dx / dy may be 0 then); false
    // means the caller uses its own io.MousePos delta.
    bool consume(double& dx, double& dy) noexcept {
        dx = dy = 0;
        if (!engaged_.load(std::memory_order_acquire) || !parked_.load(std::memory_order_acquire))
            return false;
        dx = double(dx_.exchange(0, std::memory_order_acq_rel));
        dy = double(dy_.exchange(0, std::memory_order_acq_rel));
        return true;
    }

    // Any thread (the game's ClipCursor hook): the rect a held look keeps the
    // cursor in. False unless the look is engaged with a validated, non-empty
    // rect, so a hook can never clip to a zero or half-written rect.
    bool active_clip(Rect& out) const noexcept {
        Guard guard(lock_);
        if (!engaged_.load(std::memory_order_acquire) || clip_.empty())
            return false;
        out = clip_;
        return true;
    }

    // Window thread, on every message tick. `rmb_down` is the logical right
    // button; `allowed` folds focus, panel ownership and configuration.
    WindowActions tick(bool rmb_down, bool allowed, Point cursor, const Rect& client) noexcept {
        WindowActions out;
        Guard guard(lock_);
        // `wanted` is read under the lock: a concurrent force_release (which
        // withdraws it first) can never be overtaken by this engagement.
        const bool want = wanted() && rmb_down && allowed && !client.empty();
        if (!engaged()) {
            if (!want)
                return out;
            Point at = cursor;
            if (press_known_.exchange(false, std::memory_order_acq_rel))
                at = {press_x_.load(std::memory_order_relaxed),
                      press_y_.load(std::memory_order_relaxed)};
            // The anchor stays inside the clip, or the first warp would fight it.
            at.x = std::clamp(at.x, client.left, client.right - 1);
            at.y = std::clamp(at.y, client.top, client.bottom - 1);
            anchor_x_.store(at.x);
            anchor_y_.store(at.y);
            dx_.store(0);
            dy_.store(0);
            parked_.store(raw_seen(), std::memory_order_release);
            // The validated rect is published before the look reads as engaged.
            clip_ = client;
            engaged_.store(true, std::memory_order_release);
            out.engaged_now = true;
            out.clip = true;
            out.clip_rect = client;
            if (parked() && (cursor.x != at.x || cursor.y != at.y)) {
                out.warp = true;
                out.warp_to = at;
            }
            return out;
        }
        if (!want)
            return release_locked();
        // A raw packet arriving after engagement upgrades to parking.
        if (!parked() && raw_seen())
            parked_.store(true, std::memory_order_release);
        if (client.left != clip_.left || client.top != clip_.top || client.right != clip_.right ||
            client.bottom != clip_.bottom) {
            clip_ = client;
            out.clip = true;
            out.clip_rect = client;
        }
        const Point a = anchor();
        if (parked() && (cursor.x != a.x || cursor.y != a.y)) {
            out.warp = true;
            out.warp_to = a;
        }
        return out;
    }

    // Window thread: end the look now (focus loss, capture loss, Escape).
    WindowActions release() noexcept {
        Guard guard(lock_);
        return release_locked();
    }

    // Any thread (overlay disable, device loss, shutdown, a lost editor
    // connection, the window's destruction): withdraw the request and end
    // the look atomically. The caller unclips immediately.
    WindowActions force_release() noexcept {
        wanted_.store(false, std::memory_order_release);
        press_known_.store(false, std::memory_order_release);
        Guard guard(lock_);
        return release_locked();
    }

    // Whether a WM_MOUSEMOVE should be kept from the overlay's pointer: the
    // parked cursor's warps and drift are not pointer motion.
    bool drop_mouse_move() const noexcept { return engaged() && parked(); }
    std::uint64_t packets() const noexcept { return packets_.load(std::memory_order_acquire); }

private:
    // A tiny spin lock: the guarded sections are a handful of stores, and the
    // ClipCursor hook must never block on an OS mutex inside the game.
    struct Guard {
        explicit Guard(std::atomic_flag& flag) noexcept : flag_(flag) {
            while (flag_.test_and_set(std::memory_order_acquire)) {
            }
        }
        ~Guard() { flag_.clear(std::memory_order_release); }
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        std::atomic_flag& flag_;
    };

    WindowActions release_locked() noexcept {
        WindowActions out;
        if (!engaged_.exchange(false, std::memory_order_acq_rel))
            return out;
        parked_.store(false, std::memory_order_release);
        clip_ = Rect{};
        dx_.store(0);
        dy_.store(0);
        out.released_now = true;
        out.unclip = true;
        out.warp = true;
        out.warp_to = anchor();
        return out;
    }

    static void add(std::atomic<long>& total, long delta) noexcept {
        long previous = total.load(std::memory_order_relaxed);
        while (!total.compare_exchange_weak(
            previous, std::clamp(previous + delta, -kMaxBacklog, kMaxBacklog),
            std::memory_order_acq_rel)) {
        }
    }

    std::atomic<bool> wanted_{false}, engaged_{false}, parked_{false}, raw_seen_{false};
    std::atomic<long> dx_{0}, dy_{0};
    std::atomic<long> anchor_x_{0}, anchor_y_{0};
    std::atomic<long> press_x_{0}, press_y_{0};
    std::atomic<bool> press_known_{false};
    std::atomic<std::uint64_t> packets_{0};
    mutable std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
    Rect clip_{}; // guarded by lock_
};

} // namespace dolly::boundless_look
