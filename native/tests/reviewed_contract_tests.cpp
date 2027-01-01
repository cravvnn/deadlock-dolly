#include "dolly_runtime_generated.hpp"
#include "dolly_minimap_guard.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
namespace {
#include "dolly_follow_anchor_generated.hpp"
}

// Executed by the real reviewed-contract native target.
static void minimap_guard_cases() {
    using namespace dolly;
    std::array<unsigned char, 0x100> icon{};
    const std::uintptr_t expected = 0x123456;
    std::uintptr_t table = expected;
    bool readable = true, playing = true;
    unsigned replay_reads = 0;
    const auto self = reinterpret_cast<std::uintptr_t>(&table);
    const auto item = reinterpret_cast<std::uintptr_t>(icon.data());
    const MinimapIconLayout layout{expected, 4, 128};
    const auto read = [&](std::uintptr_t address, auto& value) noexcept {
        if (!readable)
            return false;
        std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
        return true;
    };
    const auto replay = [&]() noexcept {
        ++replay_reads;
        return playing;
    };
    const auto skip = [&](bool caller = true) {
        return incomplete_minimap_icon(caller, layout, self, item, read, replay);
    };
    for (std::uint32_t type : {1u, 45u, 88u, 92u, 121u}) {
        std::memcpy(icon.data() + 4, &type, sizeof(type));
        std::uintptr_t range = 0;
        std::memcpy(icon.data() + 128, &range, sizeof(range));
        const auto before = icon;
        const bool affected = type == 45 || type == 88 || type == 92;
        replay_reads = 0;
        assert(skip() == affected);
        assert(replay_reads == unsigned(affected));
        assert(icon == before); // The guard never edits game/HUD objects.
        assert(!skip(false));
        playing = false;
        assert(!skip());
        playing = true;
        table = expected + 8;
        assert(!skip());
        table = expected;
        readable = false;
        assert(!skip());
        readable = true;
        range = 0xabcdef;
        std::memcpy(icon.data() + 128, &range, sizeof(range));
        replay_reads = 0;
        assert(!skip());
        assert(replay_reads == 0);
    }
    assert(!incomplete_minimap_icon(true, layout, 0, item, read, replay));
    assert(!incomplete_minimap_icon(true, layout, self, 0, read, replay));
}
int main() {
    minimap_guard_cases();
    using namespace dolly::reviewed;
    // Old correction profiles must never acquire the newer pawn member simply
    // because the current Python observer monitor was updated.
    static_assert(FollowTarget::OBSERVER_SERVICES_OFFSET == 0xe98);
    static_assert(sizeof(kFollowAnchorProfiles) / sizeof(*kFollowAnchorProfiles) == 21);
    unsigned reviewed_current = 0;
    for (const auto& profile : kFollowAnchorProfiles) {
        // Keep this reviewed correction independent of future camera-only reviews.
        if (!std::strcmp(profile.hash, "a4342879daa2d3665379003f5a557e1fa60032588699b3ec77a223392ef7a5b9")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28e67c0);
        } else if (!std::strcmp(profile.hash, "e1afea21fd2ad66380e0eef49b1e83e2539b3f2c4776e8f39e11f5b2db089f14")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28e47c0);
        } else if (!std::strcmp(profile.hash, "1091679e970517188ee35bb3e0f8efc1dfffe7df0a4ca948b3df8802171f3993")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28e37e0);
        } else if (!std::strcmp(profile.hash, "e65c0eff8c5073b398b28fa44546c80e49bc3df38b9a3b67ac5af250cc3fe571")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28e37e0);
        } else if (!std::strcmp(profile.hash, "1774b659d9eca955395770ab286a9af784d01a45c6264a2844721d414504f137")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28e3810);
        } else if (!std::strcmp(profile.hash, "8e218d0fcb78c2d56eb684cec53d4cc6938417797e8960dd80f8a8c443660583")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28df790);
        } else if (!std::strcmp(profile.hash, "a90c0374b9f4851a66d96377bd9cc6c19d7b68c0a955af77c8fd4f08475356a5")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28df7b0);
        } else if (!std::strcmp(profile.hash, "48a9f41aa34bd93423419d3bb9c45aeaed81846672fb878a2574e2605bd04f50")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28df7b0);
        } else if (!std::strcmp(profile.hash, "92bef55f10ac56ed4ec8fedc30467fe60ac171a447f36210d3dade3280aa8417")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28df7d0);
        } else if (!std::strcmp(profile.hash, "d6d5642fc4feb4ee04722ff5489769ebc2d0a726066a4c2c52620ec9f9e07be2")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28de7c0);
        } else if (!std::strcmp(profile.hash, "1a023557740453fe734dab1779e4058b6333615966ed059d0ddb2eb050459322")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28dc9c0);
        } else if (!std::strcmp(profile.hash, "6e6ebc465ca36057ff7e45504c7c263bcd7447b9cf26903c5df4b2f4900d09ec")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28db980);
        } else if (!std::strcmp(profile.hash, "ef72c5bc46958671e8c7d60aab4e62131f676071167db64aa2cbca6ed71ca7cc")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28db980);
        } else if (!std::strcmp(profile.hash, "d51d3ae1b8959c2fd33b28d0b86743b98ea71265b2b4c75f352fc2bdb5604443")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x28db910);
        } else if (!std::strcmp(profile.hash, "aec678c43835313cc048d4079173c580f358b3ec5449745ec44c7a4a8d71c4a3")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x27e72c0);
        } else if (!std::strcmp(profile.hash, "64f021e1dbead528f175ee20504493d6788c31566e536c9e2df93ef4942a940d") ||
                   !std::strcmp(profile.hash, "38989611a06d0ebc30da95234a3f380474d48d3e136fc4a14070ee7cb05e9246") ||
                   !std::strcmp(profile.hash, "2b603027b603aabf052072979b9a0ce7b37c43967c9816e021619f59ec5c6b24") ||
                   !std::strcmp(profile.hash, "9e03e0fbee0e16d7775f146ef56e5bbd933a6e822038baf69e873da6856da355")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x27e7290);
        } else if (!std::strcmp(profile.hash, "c0e68c05a4270f2dc35127465f9a45b508a9687a80c2872066a508a01c3f6380")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x27e7220);
        } else if (!std::strcmp(profile.hash, "79958cfe648bf4d5babdc6edcbc43a222e44b70a0c62824b0f5e4635d06daa87")) {
            ++reviewed_current;
            assert(profile.observer_services_offset == 0xe98);
            assert(profile.local_player_table == 0x27b9468);
        } else {
            assert(false && "Unexpected unreviewed Follow anchor profile");
        }
        bool composition = false, blend = false;
        for (std::size_t i = 0; i < profile.count; ++i) {
            const auto& span = profile.spans[i];
            assert(span.rva + span.size <= profile.image_size);
            composition |= span.rva == profile.composition;
            blend |= span.rva == profile.blend;
        }
        assert(composition && blend);
    }
    assert(reviewed_current == 21);
    // A network vector contains metadata between its float components. Verify
    // the shared decoder indices against a fixed layout fixture.
    unsigned char raw[36]{};
    const float expected[] = {12.f, -34.f, 56.f};
    for (unsigned i = 0; i < 3; ++i)
        std::memcpy(raw + 16 + i * 8, expected + i, 4);
    for (unsigned i = 0; i < 3; ++i) {
        float observed = 0;
        std::memcpy(&observed, raw + kViewOffsetComponents[i], 4);
        assert(observed == expected[i]);
    }
    static_assert(static_cast<unsigned>(AttachFieldIndex::scene_node) == 0);
    static_assert(static_cast<unsigned>(AttachFieldIndex::eye_angles) == 5);
    static_assert(static_cast<unsigned>(AttachFieldIndex::scene_sibling) == 7);
}
