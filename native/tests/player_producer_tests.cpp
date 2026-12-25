#include "dolly_player_producers.hpp"
#include "dolly_capture_timing.hpp"
#include "dolly_player_scene_generated.hpp"
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
#if defined(_WIN32)
#include "dolly_player_capture.hpp"
#endif

static void require(bool value) {
    if (!value)
        std::abort();
}
#if defined(_WIN32)
static unsigned producerCalls = 0;
static int __fastcall legacy_producer(std::uintptr_t a, void* object, void* mesh, void* opaque,
                                      void* params, std::uint32_t mode, unsigned char* flag,
                                      std::uint32_t* outA, std::uint32_t* outB) {
    ++producerCalls;
    require(a == 17 && object == reinterpret_cast<void*>(21) && mesh == reinterpret_cast<void*>(22));
    require(opaque == reinterpret_cast<void*>(23) && params == reinterpret_cast<void*>(24) && mode == 31);
    *flag = 1;
    *outA = 41;
    *outB = 42;
    return 43;
}
static int __fastcall september_producer(std::uintptr_t a, void* object, void* mesh, void* opaque,
                                         void* params, std::uint32_t mode, unsigned char* flag,
                                         std::uint32_t* outA, std::uint32_t* outB, std::uint32_t* outC) {
    const auto result = legacy_producer(a, object, mesh, opaque, params, mode, flag, outA, outB);
    require(outC != nullptr);
    *outC = 44;
    return result;
}
#endif
static int run_benchmarks() {
    using namespace dolly::player_capture;
    using Clock = std::chrono::steady_clock;
    auto ms_since = [](Clock::time_point t0) {
        return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    };

    // 1) ProducerTable<4096> fill (3000 entries) + update (3000 entries)
    {
        ProducerTable<4096> tbl;
        std::vector<double> samples;
        std::uint64_t sink = 0;
        for (int iter = 0; iter < 5; ++iter) {
            tbl.clear();
            const auto t0 = Clock::now();
            for (std::uint64_t i = 0; i < 3000; ++i) {
                ProducerEntry e{100 + (i / 500), i, 0x1000 + (i % 4), i,
                                static_cast<std::uint32_t>(i + 1), {}};
                tbl.store(e);
            }
            for (std::uint64_t i = 0; i < 3000; ++i) {
                ProducerEntry e{100 + (i / 500), i, 0x1000 + (i % 4), i + 1,
                                static_cast<std::uint32_t>(i + 2), {}};
                tbl.store(e);
            }
            samples.push_back(ms_since(t0));
            if (auto r = tbl.lookup(105, 2999, 0x1003))
                sink += r->owner;
        }
        std::printf("BENCH producer_store_6000: ms=[%.3f,%.3f,%.3f,%.3f,%.3f] sink=%llu\n",
                    samples[0], samples[1], samples[2], samples[3], samples[4],
                    static_cast<unsigned long long>(sink));
    }

    // 2) ProducerTable<4096> lookup (100,000 lookups over 3000 entries, 50% hit / 50% miss)
    {
        ProducerTable<4096> tbl;
        for (std::uint64_t i = 0; i < 3000; ++i) {
            ProducerEntry e{200 + (i / 500), i, 0x2000 + (i % 4), i,
                            static_cast<std::uint32_t>(i + 1), {}};
            tbl.store(e);
        }
        std::uint64_t hits = 0;
        const auto t0 = Clock::now();
        for (std::uint64_t k = 0; k < 100000; ++k) {
            const std::uint64_t idx = (k * 2654435761ULL) % 6000;
            const auto r = tbl.lookup(200 + (idx / 500), idx, 0x2000 + (idx % 4));
            if (r)
                hits += r->owner;
        }
        const double ms = ms_since(t0);
        std::printf("BENCH producer_lookup_100k: ms=%.3f hits=%llu\n", ms,
                    static_cast<unsigned long long>(hits));
    }

    // 3) ProducerTable<4096> 4-thread contention (3000 prefilled + 4x2000 store+lookup)
    {
        ProducerTable<4096> tbl;
        for (std::uint64_t i = 0; i < 3000; ++i) {
            ProducerEntry e{300, i, 0x3000, i, static_cast<std::uint32_t>(i + 1), {}};
            tbl.store(e);
        }
        std::atomic<std::uint64_t> sink{0};
        const auto t0 = Clock::now();
        std::vector<std::thread> threads;
        for (unsigned w = 0; w < 4; ++w) {
            threads.emplace_back([&, w] {
                std::uint64_t local = 0;
                for (unsigned n = 0; n < 2000; ++n) {
                    const std::uint64_t inst = 3000 + w * 2000 + n;
                    ProducerEntry e{301, inst, 0x3000, n, w + 1, {}};
                    tbl.store(e);
                    if (auto r = tbl.lookup(301, inst, 0x3000))
                        local += r->owner;
                }
                sink.fetch_add(local, std::memory_order_relaxed);
            });
        }
        for (auto& t : threads)
            t.join();
        const double ms = ms_since(t0);
        std::printf("BENCH producer_4thread_8k_ops: ms=%.3f sink=%llu\n", ms,
                    static_cast<unsigned long long>(sink.load()));
    }

    // 4) SubmittedOwners<512> lookup (200,000 DrawIndexed-style lookups over 512 entries)
    {
        SubmittedOwners<512> sub;
        std::array<ProducerEntry, 512> arr{};
        for (unsigned i = 0; i < 512; ++i)
            arr[i] = ProducerEntry{400, i * 3ULL + 7ULL, 0x4000, i, i + 10u, {}};
        const auto rev = sub.invalidate();
        require(sub.publish(rev, 0xC0, 0x4000, arr.data(), 512));
        std::uint64_t hits = 0;
        const auto t0 = Clock::now();
        for (std::uint64_t k = 0; k < 200000; ++k) {
            const std::uint64_t inst = ((k * 11400714819323198485ULL) >> 53) * 3ULL + (k & 1ULL ? 7ULL : 8ULL);
            if (auto r = sub.lookup(0xC0, 0x4000, inst))
                hits += r->owner;
        }
        const double ms = ms_since(t0);
        std::printf("BENCH submitted_lookup_200k: ms=%.3f hits=%llu\n", ms,
                    static_cast<unsigned long long>(hits));
    }

    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0)
        return run_benchmarks();
    using namespace dolly::player_capture;
    // Selecting the current reviewed module must select its exact producer and
    // table rather than reusing an older layout.
    const auto* current = reviewed_scene_profile(
        "b52a47c7a3184b7b614944390631bae4c8cbea468900472d07356cdbd837e769", 0x9c3000,
        "4be9f8cc87c3215b65497bd086a68dc40741dfdd999e742cae746d26398ca008", 0x4b5000);
    require(current && current->layout.producer == 0x5ca20 && current->layout.table == 0x61e808);
    require(current->september && current->layout.owner == 0xd8 && current->layout.gpu_buffer == 0x70);
    // Every retained pair retains its reviewed entry and ABI. Crossed pairs, missing
    // modules, changed identities and wrong PE sizes must never enable a hook.
    const std::uintptr_t entries[] = {0x5c970, 0x5ca20};
    const std::uintptr_t tables[] = {0x61e808, 0x61e808};
    static_assert(std::size(entries) == std::size(kSceneProfiles));
    static_assert(std::size(tables) == std::size(kSceneProfiles));
    unsigned profile_index = 0;
    for (const auto& scene : kSceneProfiles) {
        require(scene.layout.producer == entries[profile_index] && scene.layout.table == tables[profile_index]);
        require(scene.september);
        ++profile_index;
        for (const auto& renderer : kSceneProfiles) {
            // Two reviewed scenes may share one renderer identity (6753/6757);
            // the (scene, renderer) pair still matches iff the renderer agrees.
            const bool same_renderer = std::strcmp(renderer.renderer_hash, scene.renderer_hash) == 0
                                       && renderer.renderer_size == scene.renderer_size;
            require(reviewed_scene_profile(scene.scene_hash, scene.scene_size,
                                           renderer.renderer_hash, renderer.renderer_size) ==
                    (same_renderer ? &scene : nullptr));
        }
        require(!reviewed_scene_profile(nullptr, scene.scene_size, scene.renderer_hash, scene.renderer_size));
        require(!reviewed_scene_profile(scene.scene_hash, scene.scene_size, nullptr, scene.renderer_size));
        require(!reviewed_scene_profile("unknown", scene.scene_size, scene.renderer_hash, scene.renderer_size));
        require(!reviewed_scene_profile(scene.scene_hash, scene.scene_size, "unknown", scene.renderer_size));
        require(!reviewed_scene_profile(scene.scene_hash, scene.scene_size + 1, scene.renderer_hash, scene.renderer_size));
        require(!reviewed_scene_profile(scene.scene_hash, scene.scene_size, scene.renderer_hash, scene.renderer_size + 1));
    }
    require(profile_index == std::size(kSceneProfiles));
#if defined(_WIN32)
    // Both real producer ABIs preserve every caller-owned output and invoke
    // the selected original exactly once; a tenth output must never be lost.
    for (bool updated : {false, true}) {
        unsigned char flag = 0;
        std::uint32_t a = 0, b = 0, c = 99;
        producerCalls = 0;
        require(forward_producer(legacy_producer, updated ? september_producer : nullptr,
                                 17, reinterpret_cast<void*>(21), reinterpret_cast<void*>(22),
                                 reinterpret_cast<void*>(23), reinterpret_cast<void*>(24),
                                 31, &flag, &a, &b, updated ? &c : nullptr) == 43);
        require(producerCalls == 1 && flag == 1 && a == 41 && b == 42 && c == (updated ? 44u : 99u));
    }
#endif
    using dolly::CaptureImageAdmission;
    using dolly::capture_image_admission;
    // Real Depth05 correction: every advancing rendered image survives even
    // though floor(phase*60) repeats 7 and jumps to9.
    double previous_phase = -1;
    for (double phase : {0., .016662598, .018737793, .035400391, .052062988, .068725586, .085418701,
                         .102081299, .118743896, .119781494, .152069092}) {
        require(capture_image_admission(previous_phase, phase, true) ==
                CaptureImageAdmission::capture);
        previous_phase = phase;
        require(capture_image_admission(previous_phase, phase, false) ==
                CaptureImageAdmission::skip);
        require(capture_image_admission(previous_phase, phase, true) ==
                CaptureImageAdmission::inconsistent);
    }
    require(capture_image_admission(previous_phase, .168731689, false) ==
            CaptureImageAdmission::missing);
    require(capture_image_admission(previous_phase, -1, true) ==
            CaptureImageAdmission::inconsistent);

    CaptureImageClock clock;
    require(!clock.accept(9, -1));
    require(!clock.accept(9, std::nan("")));
    require(clock.accept(9, .119781494));
    require(clock.accept(9, .119781494));
    require(!clock.accept(10, .119781494));
    require(!clock.accept(9, .152069092));
    require(clock.matches(9, .119781494));
    require(!clock.matches(9, .152069092));
    require(clock.phase == .119781494); // Failed checks never overwrite captured time.
    clock = CaptureImageClock{};
    require(clock.accept(10, .152069092));

    CaptureEventSlots<8> slots;
    auto pinned = slots.acquire();
    require(pinned.has_value());
    slots.retain(*pinned);
    slots.release(*pinned);
    for (unsigned i = 0; i < 100000; ++i) {
        const auto slot = slots.acquire();
        require(slot && *slot != *pinned);
        slots.release(*slot);
    }
    slots.release(*pinned);
    std::vector<unsigned> full;
    for (unsigned i = 0; i < 8; ++i) {
        const auto slot = slots.acquire();
        require(slot.has_value());
        full.push_back(*slot);
    }
    require(!slots.acquire());
    for (const auto slot : full)
        slots.release(slot);
    slots.reset();
    require(slots.acquire().has_value());
    // Exercise the lifetime contract under concurrent producers. Releasing one
    // reference must not make a still-pinned event available to another writer.
    CaptureEventSlots<8> concurrent;
    std::array<std::atomic<unsigned>, 8> owners{};
    std::vector<std::thread> slot_workers;
    std::atomic<unsigned> acquisitions{0};
    for (unsigned worker = 0; worker < 4; ++worker)
        slot_workers.emplace_back([&, worker] {
            for (unsigned n = 0; n < 10000; ++n) {
                const auto slot = concurrent.acquire();
                // A bounded scan may lose every CAS to concurrent churn even
                // when capacity exists; callers may retry on a later callback.
                if (!slot)
                    continue;
                acquisitions.fetch_add(1);
                unsigned free = 0;
                require(owners[*slot].compare_exchange_strong(free, worker + 1));
                concurrent.retain(*slot);
                concurrent.release(*slot);
                if (n % 31 == 0)
                    std::this_thread::yield();
                require(owners[*slot].load() == worker + 1);
                owners[*slot].store(0);
                concurrent.release(*slot);
            }
        });
    for (auto& worker : slot_workers)
        worker.join();
    require(acquisitions.load() > 0);
    // Every reference must have been released after all producers finish.
    for (unsigned n = 0; n < 8; ++n)
        require(concurrent.acquire().has_value());
    require(!concurrent.acquire());
    for (unsigned fps : {30u, 60u, 120u, 300u, 600u})
        for (unsigned n = 0; n < 6000; ++n)
            require(capture_frame_index(double(n) / fps, fps) == n);
    for (unsigned fps : {30u, 60u, 120u, 300u, 600u})
        for (double speed : {.05, .5, 1., 2., 4.})
            for (unsigned n = 0; n < 6000; ++n)
                require(capture_frame_index(double(n) * speed / fps, fps / speed) == n);
    ProducerTable<32> table;
    ProducerEntry selected{7, 5, 100, 1, 42, {1, 2, 3, 4, 5, 6, 7, 8}};
    table.store(selected);
    const auto saved = table.lookup(7, 5, 100);
    require(saved && saved->owner == 42);
    require(!table.lookup(8, 5, 100));
    require(!table.lookup(7, 5, 101));
    auto replaced = selected;
    replaced.owner = 0;
    table.store(replaced);
    require(table.lookup(7, 5, 100)->owner == 0);
    require(saved->owner == 42); // Returned values cannot mutate under readers.
    SubmittedOwners<2> submitted;
    auto revision = submitted.invalidate();
    require(submitted.publish(revision, 123, 100, &selected, 1));
    // Preparing the next generation cannot replace the already uploaded one.
    auto next = selected;
    next.frame = 8;
    next.owner = 77;
    table.store(next);
    require(submitted.lookup(123, 100, 5)->owner == 42);
    require(!submitted.lookup(124, 100, 5));
    require(!submitted.lookup(123, 101, 5));
    submitted.invalidate();
    require(!submitted.lookup(123, 100, 5));
    require(!submitted.publish(revision, 123, 100, &selected, 1));
    revision = submitted.invalidate();
    require(submitted.publish(revision, 123, 100, &next, 1));
    require(submitted.lookup(123, 100, 5)->owner == 77);
    revision = submitted.invalidate();
    require(!submitted.publish(revision, 123, 100, &next, 3));
    require(!submitted.lookup(123, 100, 5));
    require(record_matches(5, 5, selected.record, selected.record));
    require(!record_matches(6, 5, selected.record, selected.record));
    for (unsigned i = 0; i < 8; ++i) {
        auto changed = selected;
        ++changed.record[i];
        require(!record_matches(5, 5, changed.record, selected.record));
    }
    std::vector<std::thread> workers;
    for (unsigned worker = 0; worker < 11; ++worker)
        workers.emplace_back([&, worker] {
            for (unsigned n = 0; n < 2000; ++n) {
                ProducerEntry entry{n, worker, 100, n, worker + 1, {}};
                for (auto& word : entry.record)
                    word = n;
                table.store(entry);
                const auto read = table.lookup(n, worker, 100);
                if (read) {
                    require(read->owner == worker + 1 && read->event == n);
                    for (auto word : read->record)
                        require(word == n);
                }
            }
        });
    for (auto& worker : workers)
        worker.join();
    table.clear();
    require(table.snapshot().count == 0);
    // Ring eviction + backward-shift hash index integrity + copy_matching_into:
    // Rotate far past Capacity (32) and verify exact lookup of retained entries,
    // absence of evicted entries, and O(1) records-bucket fast skip.
    {
        ProducerTable<32> ring;
        for (std::uint64_t i = 0; i < 200; ++i) {
            ProducerEntry e{500 + (i / 10), i, (i % 2 == 0) ? 0xA000ULL : 0xB000ULL, i,
                            static_cast<std::uint32_t>(i + 1), {}};
            ring.store(e);
        }
        for (std::uint64_t i = 0; i < 168; ++i)
            require(!ring.lookup(500 + (i / 10), i, (i % 2 == 0) ? 0xA000ULL : 0xB000ULL));
        for (std::uint64_t i = 168; i < 200; ++i) {
            const auto found = ring.lookup(500 + (i / 10), i, (i % 2 == 0) ? 0xA000ULL : 0xB000ULL);
            require(found && found->owner == static_cast<std::uint32_t>(i + 1));
        }
        std::vector<ProducerEntry> matched;
        ring.copy_matching_into(519, 0xA000ULL, 1000, matched);
        require(matched.size() == 5); // 190, 192, 194, 196, 198
        ring.copy_matching_into(519, 0xDEADULL, 1000, matched);
        require(matched.empty());
        // Updating an entry to owner=0 must mask it from copy_matching_into while keeping lookup.
        ProducerEntry masked{519, 190, 0xA000ULL, 999, 0, {}};
        ring.store(masked);
        require(ring.lookup(519, 190, 0xA000ULL)->owner == 0);
        ring.copy_matching_into(519, 0xA000ULL, 1000, matched);
        require(matched.size() == 4);
    }
    // SubmittedOwners duplicate-instance first-entry precedence must match linear scan.
    {
        SubmittedOwners<4> dup;
        ProducerEntry arr[2] = {
            ProducerEntry{1, 77, 0x50, 1, 111, {}},
            ProducerEntry{1, 77, 0x50, 2, 222, {}},
        };
        const auto rev = dup.invalidate();
        require(dup.publish(rev, 10, 0x50, arr, 2));
        require(dup.lookup(10, 0x50, 77)->owner == 111);
    }
    // Owner classification cache: a full cache of players keeps every player
    // and declines new owners rather than writing past its last entry.
    {
        struct Owner { std::uint32_t handle = 0; bool player = false; };
        std::array<Owner, 4> owners{};
        unsigned count = 0, rotate = 0;
        require(owner_class_remember(owners, count, rotate, 1, false));
        for (std::uint32_t handle = 2; handle <= 4; ++handle)
            require(owner_class_remember(owners, count, rotate, handle, true));
        require(count == 4);
        require(owner_class_remember(owners, count, rotate, 5, true));
        require(owners[0].handle == 5 && owners[0].player);
        bool remembered = true, threw = false;
        try {
            remembered = owner_class_remember(owners, count, rotate, 6, true);
        } catch (...) {
            threw = true;
        }
        if (threw || remembered) {
            std::puts("FAIL full player cache wrote a slot past its last entry");
            std::fflush(stdout);
            std::abort();
        }
        for (unsigned i = 0; i < owners.size(); ++i)
            require(owners[i].player && owners[i].handle != 6);
    }
    std::puts("Player producer tests passed");
}
