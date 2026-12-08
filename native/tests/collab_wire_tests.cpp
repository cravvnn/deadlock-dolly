// DLYPER01 Stage Collab presence page: the byte layout Python packs
// ("<8s10I16s96s" + 8 x "<7I7d32s48s"), decode validation, torn sequences
// and the room code chunk packing CollabCommand's join op carries.
#include "dolly_collab_wire.hpp"
#include "dolly_protocol.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace dolly;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void put_u32(std::vector<unsigned char>& bytes, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
        bytes[at + i] = static_cast<unsigned char>(v >> (8 * i));
}
void put_f64(std::vector<unsigned char>& bytes, std::size_t at, double v) {
    std::memcpy(bytes.data() + at, &v, 8);
}
void put_str(std::vector<unsigned char>& bytes, std::size_t at, const char* text) {
    std::memcpy(bytes.data() + at, text, std::strlen(text));
}

// A block packed field by field at Python's offsets (not through the C++
// struct), so a layout drift on either side fails here.
std::vector<unsigned char> python_block() {
    std::vector<unsigned char> b(kEditorCollabPageBytes, 0);
    std::memcpy(b.data(), "DLYPER01", 8);
    put_u32(b, 8, 42);                 // sequence
    put_u32(b, 12, 1);                 // abi
    put_u32(b, 16, kCollabConnected);  // state
    put_u32(b, 20, kCollabModeLan);    // mode
    put_u32(b, 24, 100);               // local peer
    put_u32(b, 28, kCollabRoleHost);   // local role
    put_u32(b, 32, kCollabRoleViewer); // default role
    put_u32(b, 36, kCollabFollowActive | kCollabHasWarning);
    put_u32(b, 40, 101);               // follow peer
    put_u32(b, 44, 3);                 // peer count
    put_str(b, 48, "DOLLY-7K4M9P");
    put_str(b, 64, "Relay is slow; LAN fallback ready.");
    struct Row {
        std::uint32_t id, role, flags, color, selected, dragging, follow;
        double pose[7];
        const char* name;
        const char* activity;
    } rows[3] = {
        {100, kCollabRoleHost, kPeerSelf | kPeerCameraValid, 0xF5A524FF, 9, 0, 0,
         {0, 0, 128, 10, 0, 0, 90}, "Andrew", "Idle"},
        {101, kCollabRoleEditor, kPeerCameraValid | kPeerDragging, 0x4FC3F7FF, 9, 9, 0,
         {-200.5, 40.25, 150, 12, 35, 0, 80}, "Alex", "Dragging Key Spot"},
        {102, kCollabRoleViewer, kPeerCameraValid | kPeerFollowingMe, 0xB388FFFF, 0, 0, 100,
         {300, -90, 220, 20, 160, 0, 0}, "Sam", "Following you"},
    };
    for (std::size_t i = 0; i < 3; ++i) {
        const std::size_t at = 160 + 164 * i;
        const Row& r = rows[i];
        put_u32(b, at + 0, r.id);
        put_u32(b, at + 4, r.role);
        put_u32(b, at + 8, r.flags);
        put_u32(b, at + 12, r.color);
        put_u32(b, at + 16, r.selected);
        put_u32(b, at + 20, r.dragging);
        put_u32(b, at + 24, r.follow);
        for (std::size_t c = 0; c < 7; ++c)
            put_f64(b, at + 28 + 8 * c, r.pose[c]);
        put_str(b, at + 84, r.name);
        put_str(b, at + 116, r.activity);
    }
    return b;
}

void layout_checks() {
    static_assert(kEditorCollabOffset == 2277376 && kMappingBytes == 2281472,
                  "DLYPER01 page offset and mapping size");
    static_assert(sizeof(CollabWireHeader) == 160 && sizeof(CollabWirePeer) == 164 &&
                      sizeof(CollabWireBlock) == 1472,
                  "DLYPER01 sizes");
    static_assert(sizeof(CollabWireBlock) <= kEditorCollabPageBytes, "DLYPER01 fits its page");
    require(offsetof(CollabWireHeader, peer_count) == 44, "peer_count offset");
    require(offsetof(CollabWirePeer, dragging_uid) == 20, "dragging_uid offset");
    require(std::memcmp(kCollabMagic, "DLYPER01", 8) == 0, "DLYPER01 magic");
    std::puts("DLYPER01 layout: 160 + 8 x 164 = 1472 bytes in a 4 KiB page at 2277376.");
}

void decode_checks() {
    const auto bytes = python_block();
    CollabSnapshot snap;
    require(decode_collab_block(bytes.data(), bytes.size(), snap), "A valid block was refused");
    require(snap.sequence == 42 && snap.connected() && snap.mode == kCollabModeLan &&
                snap.host() && snap.default_role == kCollabRoleViewer && snap.following() &&
                snap.follow_peer_id == 101 && snap.warning() && snap.peer_count == 3,
            "Header fields decoded wrong");
    require(std::strcmp(snap.room_code, "DOLLY-7K4M9P") == 0, "Room code decoded wrong");
    require(std::strcmp(snap.notice, "Relay is slow; LAN fallback ready.") == 0,
            "Notice decoded wrong");
    const CollabPeer* alex = snap.find(101);
    require(alex && std::strcmp(alex->name, "Alex") == 0 && alex->dragging() &&
                alex->dragging_uid == 9 && alex->camera_valid() && !alex->self() &&
                alex->camera[0] == -200.5 && alex->camera[1] == 40.25 && alex->camera[6] == 80 &&
                std::strcmp(alex->activity, "Dragging Key Spot") == 0 &&
                alex->color_rgba == 0x4FC3F7FF,
            "Peer row decoded wrong");
    require(snap.editing(9) == alex, "The soft-lock owner of uid 9 is not Alex");
    require(snap.editing(5) == nullptr, "An undragged uid has an owner");
    require(snap.host_peer() && snap.host_peer()->peer_id == 100, "Host peer lookup");
    require(snap.find(102) && snap.find(102)->following_me(), "Following-me flag");
    const CollabRgba c = collab_color(alex->color_rgba);
    require(c.r == 0x4F && c.g == 0xC3 && c.b == 0xF7 && c.a == 0xFF, "0xRRGGBBAA split");
    require(collab_color(0x11223300).a == 255, "Zero alpha reads opaque");
    std::puts("DLYPER01 decode: header, three peers, soft-lock owner and colours.");
}

void reject_checks() {
    CollabSnapshot keep;
    keep.peer_count = 7;
    auto refused = [&](std::vector<unsigned char> bytes, const char* what) {
        CollabSnapshot out = keep;
        if (decode_collab_block(bytes.data(), bytes.size(), out))
            throw std::runtime_error(what);
        require(out.peer_count == 7, "A refused block wrote the output");
    };
    auto block = python_block();
    {
        auto b = block;
        b[7] = '2';
        refused(b, "A wrong magic was accepted");
    }
    {
        auto b = block;
        put_u32(b, 12, 2);
        refused(b, "A newer ABI was accepted");
    }
    {
        auto b = block;
        put_u32(b, 8, 43);
        refused(b, "A torn (odd) sequence was accepted");
    }
    {
        auto b = block;
        put_u32(b, 8, 0);
        refused(b, "An unpublished (0) sequence was accepted");
    }
    {
        auto b = block;
        put_u32(b, 44, 9);
        refused(b, "Nine peers were accepted");
    }
    {
        auto b = block;
        put_u32(b, 16, 4);
        refused(b, "An unknown state was accepted");
    }
    {
        auto b = block;
        put_u32(b, 20, 2);
        refused(b, "An unknown mode was accepted");
    }
    {
        auto b = block;
        put_u32(b, 28, 3);
        refused(b, "An unknown local role was accepted");
    }
    {
        auto b = block;
        put_u32(b, 32, 2);
        refused(b, "A Host default role was accepted");
    }
    {
        auto b = block;
        std::memset(b.data() + 48, 'A', 16);
        refused(b, "An unterminated room code was accepted");
    }
    {
        auto b = block;
        std::memset(b.data() + 64, 'A', 96);
        refused(b, "An unterminated notice was accepted");
    }
    {
        auto b = block;
        std::memset(b.data() + 160 + 164 + 84, 'A', 32);
        refused(b, "An unterminated peer name was accepted");
    }
    {
        auto b = block;
        std::memset(b.data() + 160 + 164 * 2 + 116, 'A', 48);
        refused(b, "An unterminated activity was accepted");
    }
    {
        auto b = block;
        put_f64(b, 160 + 164 + 28 + 8, std::numeric_limits<double>::quiet_NaN());
        refused(b, "A NaN camera was accepted");
    }
    {
        auto b = block;
        put_f64(b, 160 + 28, std::numeric_limits<double>::infinity());
        refused(b, "An infinite camera was accepted");
    }
    {
        auto b = block;
        put_u32(b, 160 + 164 + 4, 3);
        refused(b, "An unknown peer role was accepted");
    }
    refused(std::vector<unsigned char>(block.begin(), block.begin() + 1471),
            "A short buffer was accepted");
    {
        // Rows past peer_count are never inspected (stale garbage is fine).
        auto b = block;
        put_f64(b, 160 + 164 * 5 + 28, std::numeric_limits<double>::quiet_NaN());
        std::memset(b.data() + 160 + 164 * 5 + 84, 'A', 32);
        CollabSnapshot out;
        require(decode_collab_block(b.data(), b.size(), out) && out.peer_count == 3 &&
                    out.peers[5].peer_id == 0,
                "Rows past peer_count were inspected");
    }
    {
        // A disconnected page with no peers decodes.
        auto b = block;
        put_u32(b, 16, kCollabDisconnected);
        put_u32(b, 44, 0);
        CollabSnapshot out;
        require(decode_collab_block(b.data(), b.size(), out) && !out.connected() &&
                    !out.host() && out.can_edit() && !out.view_only() && !out.editing(9),
                "A disconnected page did not decode");
    }
    {
        // A connected Viewer is view-only.
        auto b = block;
        put_u32(b, 28, kCollabRoleViewer);
        CollabSnapshot out;
        require(decode_collab_block(b.data(), b.size(), out) && out.view_only() &&
                    !out.can_edit(),
                "A connected Viewer was not view-only");
    }
    std::puts("DLYPER01 rejects: magic, ABI, torn and zero sequences, ranges, strings, NaN.");
}

void room_code_checks() {
    static_assert(kCollabCodeChunks == 4 && kCollabCodeMaxBytes == 24,
                  "The join code rides as four 6-byte chunks (24 bytes)");
    double chunks[kCollabCodeChunks]{};
    require(encode_room_code_chunks("DOLLY-7K4M9P", chunks), "Room code did not pack");
    // Byte i of chunk c at bit 8 * i: "DOLLY-" | "7K4M9P" | "" | "".
    auto pack = [](const char* six) {
        std::uint64_t chunk = 0;
        for (int i = 0; i < 6 && six[i]; ++i)
            chunk |= std::uint64_t(static_cast<unsigned char>(six[i])) << (8 * i);
        return double(chunk);
    };
    require(chunks[0] == pack("DOLLY-") && chunks[1] == pack("7K4M9P") && chunks[2] == 0.0 &&
                chunks[3] == 0.0,
            "Room code chunks 0..3");
    for (double c : chunks)
        require(c >= 0 && c < 281474976710656.0 && c == std::floor(c), "Chunks are exact 48-bit");
    char text[kCollabCodeMaxBytes + 1]{};
    require(decode_room_code_chunks(chunks, text, sizeof(text)) &&
                std::strcmp(text, "DOLLY-7K4M9P") == 0,
            "Room code did not round-trip");
    // Trimmed; a full 21-byte IPv4 LAN host:port and 24 bytes fit, 25 do not.
    require(encode_room_code_chunks("  7k4m9p \t", chunks) &&
                decode_room_code_chunks(chunks, text, sizeof(text)) &&
                std::strcmp(text, "7k4m9p") == 0,
            "A padded code was not trimmed");
    require(encode_room_code_chunks("192.168.100.200:47830", chunks) &&
                decode_room_code_chunks(chunks, text, sizeof(text)) &&
                std::strcmp(text, "192.168.100.200:47830") == 0,
            "A 21-byte IPv4 LAN address did not round-trip");
    require(chunks[0] == pack("192.16") && chunks[1] == pack("8.100.") &&
                chunks[2] == pack("200:47") && chunks[3] == pack("830"),
            "The LAN address chunks are not exact little-endian 48-bit integers");
    for (double c : chunks)
        require(c >= 0 && c < 281474976710656.0 && c == std::floor(c),
                "LAN chunks are exact 48-bit");
    require(encode_room_code_chunks("wkst-lan-host.local:4783", chunks) &&
                decode_room_code_chunks(chunks, text, sizeof(text)) &&
                std::strcmp(text, "wkst-lan-host.local:4783") == 0 && std::strlen(text) == 24,
            "A 24-byte maximum code did not round-trip");
    require(encode_room_code_chunks("~~~~~~~~~~~~~~~~~~~~~~~~", chunks) &&
                decode_room_code_chunks(chunks, text, sizeof(text)) &&
                std::strcmp(text, "~~~~~~~~~~~~~~~~~~~~~~~~") == 0,
            "A 24-byte high-ASCII code did not stay exact");
    require(!encode_room_code_chunks("192.168.100.200:47830123x", chunks) && chunks[0] == 0 &&
                chunks[1] == 0 && chunks[2] == 0 && chunks[3] == 0,
            "A 25-byte code was accepted or left chunks set");
    require(!encode_room_code_chunks("", chunks), "An empty code was accepted");
    require(!encode_room_code_chunks("   ", chunks), "A blank code was accepted");
    require(!encode_room_code_chunks(nullptr, chunks), "A null code was accepted");
    require(!encode_room_code_chunks("DOLLY 7K", chunks), "An inner space was accepted");
    require(!encode_room_code_chunks("DOLLY-\xC3\xA9", chunks), "Non-ASCII was accepted");
    const double bad_chunks[kCollabCodeChunks] = {1.5, 0, 0, 0};
    require(!decode_room_code_chunks(bad_chunks, text, sizeof(text)), "A fractional chunk");
    const double big_chunks[kCollabCodeChunks] = {0, 0, 0, 281474976710656.0};
    require(!decode_room_code_chunks(big_chunks, text, sizeof(text)), "A 2^48 fourth chunk");
    require(!decode_room_code_chunks(chunks, text, kCollabCodeMaxBytes),
            "A short output buffer");
    std::puts("Room code chunks: four exact little-endian 48-bit integers round-trip "
              "(room codes, 21-byte IPv4 LAN host:port, 24-byte maximum).");
}
} // namespace

int main() {
    try {
        layout_checks();
        decode_checks();
        reject_checks();
        room_code_checks();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "collab_wire_tests: %s\n", error.what());
        return 1;
    }
    std::puts("Collab wire tests passed.");
    return 0;
}
