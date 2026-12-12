// DLYPER01 Stage Collab presence page: the byte layout Python packs
// ("<8s10I16s96s" + 8 x "<7I7d32s48sffffI"), decode validation, torn
// sequences, the room code / display name / passcode chunk packing and the
// argument shapes of every CollabCommand op (0..17).
#include "dolly_collab_wire.hpp"
#include "dolly_editor.hpp"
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
void put_f32(std::vector<unsigned char>& bytes, std::size_t at, float v) {
    std::memcpy(bytes.data() + at, &v, 4);
}
constexpr std::size_t kRow = 184; // one peer row
void put_str(std::vector<unsigned char>& bytes, std::size_t at, const char* text) {
    std::memcpy(bytes.data() + at, text, std::strlen(text));
}

// A block packed field by field at Python's offsets (not through the C++
// struct), so a layout drift on either side fails here.
std::vector<unsigned char> python_block() {
    std::vector<unsigned char> b(kEditorCollabPageBytes, 0);
    std::memcpy(b.data(), "DLYPER01", 8);
    put_u32(b, 8, 42);                 // sequence
    put_u32(b, 12, 2);                 // abi
    put_u32(b, 16, kCollabConnected);  // state
    put_u32(b, 20, kCollabModeLan);    // mode
    put_u32(b, 24, 100);               // local peer
    put_u32(b, 28, kCollabRoleHost);   // local role
    put_u32(b, 32, kCollabRoleViewer); // default role
    put_u32(b, 36, kCollabFollowActive | kCollabHasWarning | kCollabMirrorTimeline);
    put_u32(b, 40, 101);               // follow peer
    put_u32(b, 44, 3);                 // peer count
    put_str(b, 48, "DOLLY-7K4M9P");
    put_str(b, 64, "Relay is slow; LAN fallback ready.");
    struct Row {
        std::uint32_t id, role, flags, color, selected, dragging, follow;
        double pose[7];
        const char* name;
        const char* activity;
        float playhead, duration;
        std::uint32_t timeline;
    } rows[3] = {
        {100, kCollabRoleHost, kPeerSelf | kPeerCameraValid, 0xF5A524FF, 9, 0, 0,
         {0, 0, 128, 10, 0, 0, 90}, "Andrew", "Idle", 0.0f, 8.0f, kPeerTlHasTimeline},
        {101, kCollabRoleEditor, kPeerCameraValid | kPeerDragging, 0x4FC3F7FF, 9, 9, 0,
         {-200.5, 40.25, 150, 12, 35, 0, 80}, "Alex", "Dragging Key Spot", 2.75f, 12.5f,
         kPeerTlPlaying | kPeerTlLoop | kPeerTlHasTimeline},
        {102, kCollabRoleViewer, kPeerCameraValid | kPeerFollowingMe, 0xB388FFFF, 0, 0, 100,
         {300, -90, 220, 20, 160, 0, 0}, "Sam", "Following you", 0.0f, 0.0f, 0u},
    };
    for (std::size_t i = 0; i < 3; ++i) {
        const std::size_t at = 160 + kRow * i;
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
        put_f32(b, at + 164, r.playhead);
        put_f32(b, at + 168, r.duration);
        put_f32(b, at + 172, 0.0f); // reserved_f0
        put_f32(b, at + 176, 0.0f); // reserved_f1
        put_u32(b, at + 180, r.timeline);
    }
    return b;
}

void layout_checks() {
    static_assert(kEditorCollabOffset == 2277376 && kEditorFxFilterOffset == 2281472 &&
                      kEditorStageFxCpOffset == 2297856 &&
                      kEditorStageConstraintsOffset == 2314240 && kMappingBytes == 2330624,
                  "DLYPER01 page offset and mapping size");
    static_assert(kCollabAbi == 2, "DLYPER01 ABI 2 (peer timeline fields)");
    static_assert(sizeof(CollabWireHeader) == 160 && sizeof(CollabWirePeer) == 184 &&
                      sizeof(CollabWireBlock) == 1632,
                  "DLYPER01 sizes");
    static_assert(kCollabMirrorTimeline == 8u && kPeerTlPlaying == 1u && kPeerTlLoop == 2u &&
                      kPeerTlHasTimeline == 4u,
                  "DLYPER01 timeline flag bits");
    static_assert(sizeof(CollabWireBlock) <= kEditorCollabPageBytes, "DLYPER01 fits its page");
    require(offsetof(CollabWireHeader, peer_count) == 44, "peer_count offset");
    require(offsetof(CollabWirePeer, dragging_uid) == 20, "dragging_uid offset");
    require(offsetof(CollabWirePeer, playhead_s) == 164 &&
                offsetof(CollabWirePeer, duration_s) == 168 &&
                offsetof(CollabWirePeer, reserved_f0) == 172 &&
                offsetof(CollabWirePeer, reserved_f1) == 176 &&
                offsetof(CollabWirePeer, timeline_flags) == 180,
            "peer timeline offsets");
    require(std::memcmp(kCollabMagic, "DLYPER01", 8) == 0, "DLYPER01 magic");
    std::puts("DLYPER01 layout: 160 + 8 x 184 = 1632 bytes in a 4 KiB page at 2277376.");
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
    require(alex->playhead_s == 2.75f && alex->duration_s == 12.5f && alex->playing() &&
                alex->looping() && alex->has_timeline(),
            "Peer timeline decoded wrong");
    const CollabPeer* sam = snap.find(102);
    require(sam && !sam->playing() && !sam->looping() && !sam->has_timeline() &&
                sam->playhead_s == 0.0f,
            "A peer without a timeline decoded one");
    require(snap.find(100)->has_timeline() && !snap.find(100)->playing() &&
                snap.find(100)->duration_s == 8.0f,
            "A paused timeline decoded wrong");
    require(snap.mirroring_timeline(), "The mirror flag with Follow did not mirror");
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
        put_u32(b, 12, 3);
        refused(b, "A newer ABI was accepted");
    }
    {
        auto b = block;
        put_u32(b, 12, 1);
        refused(b, "An ABI 1 (164-byte row) block was accepted");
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
        std::memset(b.data() + 160 + kRow + 84, 'A', 32);
        refused(b, "An unterminated peer name was accepted");
    }
    {
        auto b = block;
        std::memset(b.data() + 160 + kRow * 2 + 116, 'A', 48);
        refused(b, "An unterminated activity was accepted");
    }
    {
        auto b = block;
        put_f64(b, 160 + kRow + 28 + 8, std::numeric_limits<double>::quiet_NaN());
        refused(b, "A NaN camera was accepted");
    }
    {
        auto b = block;
        put_f64(b, 160 + 28, std::numeric_limits<double>::infinity());
        refused(b, "An infinite camera was accepted");
    }
    {
        auto b = block;
        put_u32(b, 160 + kRow + 4, 3);
        refused(b, "An unknown peer role was accepted");
    }
    // Peer timeline fields: finite, 0 .. 86400 s, known flag bits only.
    const struct {
        std::size_t at;
        float v;
        const char* what;
    } bad_times[] = {
        {164, std::numeric_limits<float>::quiet_NaN(), "A NaN playhead was accepted"},
        {164, std::numeric_limits<float>::infinity(), "An infinite playhead was accepted"},
        {164, -0.5f, "A negative playhead was accepted"},
        {164, 86400.5f, "A playhead past a day was accepted"},
        {168, std::numeric_limits<float>::quiet_NaN(), "A NaN duration was accepted"},
        {168, -1.0f, "A negative duration was accepted"},
        {168, 90000.0f, "A duration past a day was accepted"},
    };
    for (const auto& bad : bad_times) {
        auto b = block;
        put_f32(b, 160 + kRow + bad.at, bad.v);
        refused(b, bad.what);
    }
    for (std::uint32_t bit : {16u, 32u, 0x80000000u}) {
        auto b = block;
        put_u32(b, 160 + kRow + 180, kPeerTlHasTimeline | bit);
        refused(b, "An unknown timeline flag was accepted");
    }
    {
        auto b = block;
        put_u32(b, 160 + kRow + 180, kPeerTlHasTimeline | kPeerTlCleanView);
        CollabSnapshot out;
        require(decode_collab_block(b.data(), b.size(), out) && out.find(101)->clean_view(),
                "The clean-view timeline flag did not decode");
    }
    {
        // The one-day limits themselves decode.
        auto b = block;
        put_f32(b, 160 + kRow + 164, 86400.0f);
        put_f32(b, 160 + kRow + 168, 86400.0f);
        CollabSnapshot out;
        require(decode_collab_block(b.data(), b.size(), out) &&
                    out.find(101)->playhead_s == 86400.0f,
                "A one-day playhead was refused");
    }
    {
        // Mirroring needs Follow: the flag alone does not mirror, while the
        // preference bit travels independently of active Follow state.
        auto b = block;
        put_u32(b, 36, kCollabMirrorTimeline | kCollabMirrorPref);
        CollabSnapshot out;
        require(decode_collab_block(b.data(), b.size(), out) && !out.following() &&
                    !out.mirroring_timeline() && out.mirror_pref(),
                "The mirror flags did not decode independently of Follow");
    }
    refused(std::vector<unsigned char>(block.begin(), block.begin() + 1631),
            "A short buffer was accepted");
    {
        // Rows past peer_count are never inspected (stale garbage is fine).
        auto b = block;
        put_f64(b, 160 + kRow * 5 + 28, std::numeric_limits<double>::quiet_NaN());
        std::memset(b.data() + 160 + kRow * 5 + 84, 'A', 32);
        put_u32(b, 160 + kRow * 5 + 180, 0xFFu);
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
    std::puts("DLYPER01 rejects: magic, ABI, torn and zero sequences, ranges, strings, NaN, "
              "timeline range and flags.");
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
void text_chunk_checks() {
    double chunks[kCollabCodeChunks]{};
    char text[kCollabCodeMaxBytes + 1]{};
    // Display names keep inner spaces; the ends are trimmed.
    require(encode_collab_code_chunks("  Andrew B. ", chunks) &&
                decode_collab_code_chunks(chunks, text, sizeof(text)) &&
                std::strcmp(text, "Andrew B.") == 0,
            "A display name with a space did not round-trip");
    require(encode_collab_code_chunks("Twenty-Four Char Name!!!", chunks) &&
                decode_collab_code_chunks(chunks, text, sizeof(text)) && std::strlen(text) == 24,
            "A 24-byte name did not round-trip");
    require(!encode_collab_code_chunks("Twenty-Five Char Name!!!!", chunks) && chunks[0] == 0,
            "A 25-byte name was accepted");
    require(!encode_collab_code_chunks("", chunks), "An empty name was accepted");
    require(encode_collab_code_chunks("   ", chunks, true) && chunks[0] == 0 && chunks[3] == 0 &&
                decode_collab_code_chunks(chunks, text, sizeof(text)) && text[0] == 0,
            "A cleared passcode did not pack as zero chunks");
    require(!encode_collab_code_chunks("Andr\xC3\xA9", chunks), "A non-ASCII name was accepted");
    require(!encode_collab_code_chunks("tab\tin", chunks), "A control byte was accepted");
    require(!encode_collab_code_chunks(nullptr, chunks, true), "A null text was accepted");
    // The decoder refuses gaps, control bytes and padded ends.
    auto pack = [](const char (&bytes)[24]) {
        double out[kCollabCodeChunks]{};
        for (std::size_t c = 0; c < kCollabCodeChunks; ++c) {
            std::uint64_t chunk = 0;
            for (std::size_t b = 0; b < 6; ++b)
                chunk |= std::uint64_t(static_cast<unsigned char>(bytes[c * 6 + b])) << (8 * b);
            out[c] = double(chunk);
        }
        return std::vector<double>(out, out + kCollabCodeChunks);
    };
    const char gap[24] = {'a', 'b', 0, 'c'};
    require(!decode_collab_code_chunks(pack(gap).data(), text, sizeof(text)),
            "A text with a NUL gap decoded");
    const char ctrl[24] = {'a', 0x07, 'b'};
    require(!decode_collab_code_chunks(pack(ctrl).data(), text, sizeof(text)),
            "A control byte decoded");
    const char lead[24] = {' ', 'a'};
    require(!decode_collab_code_chunks(pack(lead).data(), text, sizeof(text)),
            "A leading space decoded");
    std::puts("Display name / passcode chunks: inner spaces, 24-byte limit, empty Clear.");
}

void command_checks() {
    static_assert(kCollabOpCopyPeerTimeline == 12 && kCollabOpPushTimelineAll == 13 &&
                      kCollabOpSetDisplayName == 14 && kCollabOpSetPasscode == 15 &&
                      kCollabOpSetTimelineMirror == 16 && kCollabOpSetLocalPlayback == 17 &&
                      kCollabOpLast == 17 && kCollabOpCount == 18,
                  "CollabCommand ops 12..17");
    static_assert(kCollabOpOpenDesktop == 0 && kCollabOpDragLock == 11,
                  "CollabCommand ops 0..11 unchanged");
    auto op = [](unsigned id) {
        CameraPose p{};
        p[0] = double(id);
        return p;
    };
    // 12 Copy peer timeline: a peer id, nothing else.
    CameraPose copy = op(kCollabOpCopyPeerTimeline);
    require(valid_collab_command(101, copy), "Copy peer timeline was rejected");
    require(!valid_collab_command(0, copy), "Copy peer timeline without a peer was accepted");
    copy[3] = 1;
    require(!valid_collab_command(101, copy), "Copy peer timeline with pose[3] was accepted");
    // 13 Push my timeline to everyone: no arguments.
    CameraPose push = op(kCollabOpPushTimelineAll);
    require(valid_collab_command(0, push), "Push timeline was rejected");
    require(!valid_collab_command(1, push), "Push timeline with a value was accepted");
    push[6] = 1;
    require(!valid_collab_command(0, push), "Push timeline with pose[6] was accepted");
    // 14 Display name: custom text (value 0) or the Steam name (value 1, no text).
    CameraPose name = op(kCollabOpSetDisplayName);
    require(encode_collab_code_chunks("Andrew B.", &name[1]), "A name did not pack");
    require(valid_collab_command(0, name), "A custom display name was rejected");
    require(!valid_collab_command(1, name), "Use Steam name with text was accepted");
    require(!valid_collab_command(2, name), "A display name value 2 was accepted");
    CameraPose steam = op(kCollabOpSetDisplayName);
    require(valid_collab_command(1, steam), "Use Steam name was rejected");
    require(!valid_collab_command(0, steam), "An empty custom display name was accepted");
    name[5] = 1;
    require(!valid_collab_command(0, name), "A display name with pose[5] was accepted");
    CameraPose torn = op(kCollabOpSetDisplayName);
    torn[1] = 1.5;
    require(!valid_collab_command(0, torn), "A fractional name chunk was accepted");
    // 15 Passcode: text or empty (clear); value 0 only.
    CameraPose pass = op(kCollabOpSetPasscode);
    require(encode_collab_code_chunks("hunter 2", &pass[1]), "A passcode did not pack");
    require(valid_collab_command(0, pass), "A passcode was rejected");
    require(!valid_collab_command(1, pass), "A passcode with value 1 was accepted");
    require(valid_collab_command(0, op(kCollabOpSetPasscode)), "Clearing the passcode failed");
    pass[6] = 2;
    require(!valid_collab_command(0, pass), "A passcode with pose[6] was accepted");
    // 16 Timeline mirror: 0 | 1.
    CameraPose mirror = op(kCollabOpSetTimelineMirror);
    require(valid_collab_command(0, mirror) && valid_collab_command(1, mirror),
            "The timeline mirror switch was rejected");
    require(!valid_collab_command(2, mirror), "A timeline mirror value 2 was accepted");
    mirror[1] = 1;
    require(!valid_collab_command(1, mirror), "A timeline mirror with pose[1] was accepted");
    // 17 Local playback: playing, playhead, loop, duration, clean_view.
    CameraPose play = op(kCollabOpSetLocalPlayback);
    play[1] = 2.5;
    play[2] = 1;
    play[3] = 12;
    play[4] = 1;
    require(valid_collab_command(1, play) && valid_collab_command(0, play),
            "Local playback was rejected");
    require(!valid_collab_command(2, play), "Local playback value 2 was accepted");
    CameraPose edge = play;
    edge[1] = 86400;
    edge[3] = 86400;
    require(valid_collab_command(1, edge), "A one-day playhead was rejected");
    const struct {
        std::size_t slot;
        double v;
        const char* what;
    } bad[] = {
        {1, -0.01, "A negative playhead was accepted"},
        {1, 86400.5, "A playhead past a day was accepted"},
        {1, std::numeric_limits<double>::quiet_NaN(), "A NaN playhead was accepted"},
        {2, 2, "A loop flag 2 was accepted"},
        {3, -1, "A negative duration was accepted"},
        {3, 1e9, "A huge duration was accepted"},
        {4, 2, "Local playback with clean_view 2 was accepted"},
        {5, 1, "Local playback with pose[5] was accepted"},
        {6, 1, "Local playback with pose[6] was accepted"},
    };
    for (const auto& b : bad) {
        CameraPose p = play;
        p[b.slot] = b.v;
        require(!valid_collab_command(1, p), b.what);
    }
    require(!valid_collab_command(0, op(kCollabOpCount)), "Op 18 was accepted");
    require(!valid_collab_command(0, op(kCollabOpLast + 100)), "Op 117 was accepted");
    // The earlier ops still validate as before.
    CameraPose drag = op(kCollabOpDragLock);
    drag[1] = 1;
    require(valid_collab_command(9, drag), "Drag lock regressed");
    CameraPose follow = op(kCollabOpFollowPeer);
    require(valid_collab_command(0, follow) && valid_collab_command(101, follow),
            "Follow regressed");
    std::puts("CollabCommand ops 12..17: copy / push timeline, display name, passcode, "
              "timeline mirror and local playback argument shapes.");
}
} // namespace

int main() {
    try {
        layout_checks();
        decode_checks();
        reject_checks();
        room_code_checks();
        text_chunk_checks();
        command_checks();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "collab_wire_tests: %s\n", error.what());
        return 1;
    }
    std::puts("Collab wire tests passed.");
    return 0;
}
