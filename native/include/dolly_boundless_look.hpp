#pragma once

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

struct WindowActions {
    bool clip = false;
    Rect clip_rect{};
    bool unclip = false;
    bool warp = false;
    Point warp_to{};
    bool engaged_now = false;
    bool released_now = false;
};

class Controller {
public:
    static constexpr long kMaxPacket = 2000;
    static constexpr long kMaxBacklog = 200000;

    bool request(bool on) noexcept {
        if (!on) {
            Guard guard(lock_);
            const bool was = wanted_.exchange(false, std::memory_order_acq_rel);
            return was && engaged_.load(std::memory_order_acquire);
        }
        wanted_.store(true, std::memory_order_release);
        return false;
    }
    bool wanted() const noexcept { return wanted_.load(std::memory_order_acquire); }
    bool engaged() const noexcept { return engaged_.load(std::memory_order_acquire); }
    bool parked() const noexcept { return parked_.load(std::memory_order_acquire); }
    Point anchor() const noexcept { return {anchor_x_.load(), anchor_y_.load()}; }

    void note_press(Point at) noexcept {
        press_x_.store(at.x, std::memory_order_relaxed);
        press_y_.store(at.y, std::memory_order_relaxed);
        press_known_.store(true, std::memory_order_release);
    }
    void note_button_up() noexcept { press_known_.store(false, std::memory_order_release); }
    bool press_known() const noexcept { return press_known_.load(std::memory_order_acquire); }

    void add_raw(long dx, long dy) noexcept {
        raw_seen_.store(true, std::memory_order_release);
        if (!engaged_.load(std::memory_order_acquire))
            return;
        add(dx_, std::clamp(dx, -kMaxPacket, kMaxPacket));
        add(dy_, std::clamp(dy, -kMaxPacket, kMaxPacket));
        packets_.fetch_add(1, std::memory_order_acq_rel);
    }
    bool raw_seen() const noexcept { return raw_seen_.load(std::memory_order_acquire); }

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
            at.x = std::clamp(at.x, client.left, client.right - 1);
            at.y = std::clamp(at.y, client.top, client.bottom - 1);
            anchor_x_.store(at.x);
            anchor_y_.store(at.y);
            dx_.store(0);
            dy_.store(0);
            parked_.store(raw_seen(), std::memory_order_release);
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

    WindowActions release() noexcept {
        Guard guard(lock_);
        return release_locked();
    }

    WindowActions force_release() noexcept {
        wanted_.store(false, std::memory_order_release);
        press_known_.store(false, std::memory_order_release);
        Guard guard(lock_);
        return release_locked();
    }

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
    Rect clip_{};
};

}
