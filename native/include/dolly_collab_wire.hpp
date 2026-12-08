#pragma once
// Stage Mode Collab presence page (DLYPER01, editor -> native).
//
// The editor's collab session publishes the room, the local peer and up to
// eight peers (their cameras, selection, soft-lock drags and activity) into
// one seqlocked 4 KiB page at kEditorCollabOffset. The layout is Python's
// struct "<8s10I16s96s" followed by eight "<7I7d32s48sffffI" peer rows,
// packed with no padding:
//
//   header (160 bytes)
//     0  magic[8]        "DLYPER01"
//     8  sequence        seqlock word: odd while writing, even when stable
//    12  abi             kCollabAbi (2)
//    16  state           0 Disconnected, 1 Connecting, 2 Connected, 3 Error
//    20  mode            0 Relay, 1 LAN
//    24  local_peer_id
//    28  local_role      0 Viewer, 1 Editor, 2 Host
//    32  default_role    0 Viewer, 1 Editor (the room's workshop default)
//    36  flags           bit0 follow active, bit1 has passcode, bit2 warning,
//                        bit3 mirror the followed peer's Anim timeline
//    40  follow_peer_id  the peer the local camera follows (0 none)
//    44  peer_count      0..8 valid rows
//    48  room_code[16]   "DOLLY-XXXXXX" (NUL-terminated)
//    64  notice[96]      the warning / status line (NUL-terminated)
//   peer row (184 bytes) x 8 at 160 + 184 * i
//     0  peer_id, role, flags, color_rgba, selected_uid, dragging_uid,
//        follow_peer_id (7 x u32)
//    28  camera_pose[7]  x, y, z, pitch, yaw, roll (Source degrees) and the
//                        horizontal FOV in degrees (0: the viewer's own lens)
//    84  name[32]        UTF-8 display name (NUL-terminated)
//   116  activity[48]    UTF-8 live activity line (NUL-terminated)
//   164  playhead_s      f32 the peer's Anim playhead (finite, 0 .. 86400 s)
//   168  duration_s      f32 its timeline duration (finite, 0 .. 86400 s)
//   172  reserved_f0, reserved_f1 (f32, 0)
//   180  timeline_flags  bit0 playing, bit1 loop, bit2 has a timeline
//
// Peer flags: bit0 camera valid, bit1 dragging, bit2 is self, bit3 following
// me. color_rgba is 0xRRGGBBAA. Unknown timeline_flags bits are refused.
//
// EditorAction::CollabCommand (218) carries the UI's requests back: pose[0]
// is the op (kCollabOp*), `value` and pose[1..4] its arguments (see
// dolly_editor.hpp and dolly/editor_wire.py COLLAB_OPS). A room code (or a LAN
// host:port) rides as four exact 48-bit little-endian chunks of six bytes
// each (encode_room_code_chunks), the same packing as the Anim marker rename;
// a display name or passcode uses the same chunks (encode_collab_code_chunks).
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace dolly {
constexpr char kCollabMagic[8] = {'D', 'L', 'Y', 'P', 'E', 'R', '0', '1'};
constexpr std::uint32_t kCollabAbi = 2;
constexpr std::size_t kCollabMaxPeers = 8;
constexpr std::size_t kCollabRoomCodeBytes = 16, kCollabNoticeBytes = 96;
constexpr std::size_t kCollabNameBytes = 32, kCollabActivityBytes = 48;

// Header state / mode / roles.
constexpr std::uint32_t kCollabDisconnected = 0, kCollabConnecting = 1, kCollabConnected = 2,
                        kCollabError = 3;
constexpr std::uint32_t kCollabModeRelay = 0, kCollabModeLan = 1;
constexpr std::uint32_t kCollabRoleViewer = 0, kCollabRoleEditor = 1, kCollabRoleHost = 2;
// Header flags.
constexpr std::uint32_t kCollabFollowActive = 1u, kCollabHasPasscode = 2u,
                        kCollabHasWarning = 4u, kCollabMirrorTimeline = 1u << 3,
                        kCollabMirrorPref = 1u << 4;
// Peer flags.
constexpr std::uint32_t kPeerCameraValid = 1u, kPeerDragging = 2u, kPeerSelf = 4u,
                        kPeerFollowingMe = 8u;
// Peer timeline_flags.
constexpr std::uint32_t kPeerTlPlaying = 1u, kPeerTlLoop = 2u, kPeerTlHasTimeline = 4u,
                        kPeerTlCleanView = 8u;
constexpr std::uint32_t kPeerTlKnown =
    kPeerTlPlaying | kPeerTlLoop | kPeerTlHasTimeline | kPeerTlCleanView;
// The longest playhead / duration a peer row carries (one day).
constexpr float kCollabTimelineMaxSeconds = 86400.0f;

#pragma pack(push, 1)
struct CollabWireHeader {
    char magic[8];
    std::uint32_t sequence, abi, state, mode, local_peer_id, local_role, default_role, flags,
        follow_peer_id, peer_count;
    char room_code[kCollabRoomCodeBytes];
    char notice[kCollabNoticeBytes];
};
struct CollabWirePeer {
    std::uint32_t peer_id, role, flags, color_rgba, selected_uid, dragging_uid, follow_peer_id;
    double camera_pose[7];
    char name[kCollabNameBytes];
    char activity[kCollabActivityBytes];
    float playhead_s, duration_s, reserved_f0, reserved_f1;
    std::uint32_t timeline_flags;
};
struct CollabWireBlock {
    CollabWireHeader header;
    CollabWirePeer peers[kCollabMaxPeers];
};
#pragma pack(pop)
static_assert(sizeof(CollabWireHeader) == 160, "Python <8s10I16s96s header layout");
static_assert(sizeof(CollabWirePeer) == 184, "Python <7I7d32s48sffffI peer layout");
static_assert(sizeof(CollabWireBlock) == 1632, "DLYPER01 block size");
static_assert(offsetof(CollabWireHeader, sequence) == 8, "Seqlocked DLYPER01 layout");
static_assert(offsetof(CollabWireHeader, room_code) == 48 &&
                  offsetof(CollabWireHeader, notice) == 64,
              "Python DLYPER01 header string offsets");
static_assert(offsetof(CollabWirePeer, camera_pose) == 28 &&
                  offsetof(CollabWirePeer, name) == 84 &&
                  offsetof(CollabWirePeer, activity) == 116 &&
                  offsetof(CollabWirePeer, playhead_s) == 164 &&
                  offsetof(CollabWirePeer, duration_s) == 168 &&
                  offsetof(CollabWirePeer, timeline_flags) == 180,
              "Python DLYPER01 peer field offsets");

// One decoded peer row; strings always NUL-terminated.
struct CollabPeer {
    std::uint32_t peer_id = 0, role = 0, flags = 0, color_rgba = 0, selected_uid = 0,
                  dragging_uid = 0, follow_peer_id = 0;
    std::array<double, 7> camera{};
    char name[kCollabNameBytes]{};
    char activity[kCollabActivityBytes]{};
    float playhead_s = 0.0f, duration_s = 0.0f;
    std::uint32_t timeline_flags = 0;
    bool self() const noexcept { return (flags & kPeerSelf) != 0; }
    bool camera_valid() const noexcept { return (flags & kPeerCameraValid) != 0; }
    bool dragging() const noexcept { return (flags & kPeerDragging) != 0 && dragging_uid != 0; }
    bool following_me() const noexcept { return (flags & kPeerFollowingMe) != 0; }
    bool playing() const noexcept { return (timeline_flags & kPeerTlPlaying) != 0; }
    bool looping() const noexcept { return (timeline_flags & kPeerTlLoop) != 0; }
    bool has_timeline() const noexcept { return (timeline_flags & kPeerTlHasTimeline) != 0; }
    bool clean_view() const noexcept { return (timeline_flags & kPeerTlCleanView) != 0; }
};

// The last stable DLYPER01 page the overlay reads.
struct CollabSnapshot {
    std::uint32_t sequence = 0, state = kCollabDisconnected, mode = kCollabModeRelay,
                  local_peer_id = 0, local_role = kCollabRoleViewer,
                  default_role = kCollabRoleEditor, flags = 0, follow_peer_id = 0,
                  peer_count = 0;
    char room_code[kCollabRoomCodeBytes]{};
    char notice[kCollabNoticeBytes]{};
    std::array<CollabPeer, kCollabMaxPeers> peers{};

    bool connected() const noexcept { return state == kCollabConnected; }
    bool host() const noexcept { return connected() && local_role == kCollabRoleHost; }
    bool can_edit() const noexcept {
        return !connected() || local_role == kCollabRoleEditor || local_role == kCollabRoleHost;
    }
    bool view_only() const noexcept { return connected() && local_role == kCollabRoleViewer; }
    bool warning() const noexcept { return (flags & kCollabHasWarning) != 0 && notice[0]; }
    bool following() const noexcept {
        return (flags & kCollabFollowActive) != 0 && follow_peer_id != 0;
    }
    // Following a peer with "Mirror followed peer's timeline" on.
    bool mirroring_timeline() const noexcept {
        return following() && (flags & kCollabMirrorTimeline) != 0;
    }
    bool mirror_pref() const noexcept { return (flags & kCollabMirrorPref) != 0; }
    const CollabPeer* find(std::uint32_t peer_id) const noexcept {
        for (std::uint32_t i = 0; i < peer_count && i < kCollabMaxPeers; ++i)
            if (peers[i].peer_id == peer_id)
                return &peers[i];
        return nullptr;
    }
    const CollabPeer* host_peer() const noexcept {
        for (std::uint32_t i = 0; i < peer_count && i < kCollabMaxPeers; ++i)
            if (peers[i].role == kCollabRoleHost)
                return &peers[i];
        return nullptr;
    }
    // The remote peer holding a soft-lock drag on `uid` (null when none).
    const CollabPeer* editing(std::uint32_t uid) const noexcept {
        if (!uid || !connected())
            return nullptr;
        for (std::uint32_t i = 0; i < peer_count && i < kCollabMaxPeers; ++i)
            if (!peers[i].self() && peers[i].dragging() && peers[i].dragging_uid == uid)
                return &peers[i];
        return nullptr;
    }
};

inline const char* collab_role_label(std::uint32_t role) noexcept {
    return role == kCollabRoleHost ? "Host" : role == kCollabRoleEditor ? "Editor" : "Viewer";
}

namespace collab_wire_detail {
inline bool terminated(const char* text, std::size_t size) noexcept {
    return std::memchr(text, 0, size) != nullptr;
}
} // namespace collab_wire_detail

// Decodes one DLYPER01 block (at least sizeof(CollabWireBlock) bytes, as read
// under the seqlock). Refuses a wrong magic or ABI, an unpublished (0) or
// odd (torn) sequence, an out-of-range state / mode / role, more than eight
// peers, an unterminated string, a non-finite camera, an out-of-range
// playhead / duration or an unknown timeline flag on a listed peer.
// `out` is only written on success.
inline bool decode_collab_block(const void* bytes, std::size_t size,
                                CollabSnapshot& out) noexcept {
    using collab_wire_detail::terminated;
    if (!bytes || size < sizeof(CollabWireBlock))
        return false;
    CollabWireBlock block;
    std::memcpy(&block, bytes, sizeof(block));
    const CollabWireHeader& h = block.header;
    if (std::memcmp(h.magic, kCollabMagic, sizeof(kCollabMagic)) != 0 || h.abi != kCollabAbi)
        return false;
    if (h.sequence == 0 || (h.sequence & 1u) != 0)
        return false;
    if (h.state > kCollabError || h.mode > kCollabModeLan || h.local_role > kCollabRoleHost ||
        h.default_role > kCollabRoleEditor || h.peer_count > kCollabMaxPeers)
        return false;
    if (!terminated(h.room_code, sizeof(h.room_code)) || !terminated(h.notice, sizeof(h.notice)))
        return false;
    CollabSnapshot snap;
    for (std::uint32_t i = 0; i < h.peer_count; ++i) {
        const CollabWirePeer& p = block.peers[i];
        if (p.role > kCollabRoleHost || !terminated(p.name, sizeof(p.name)) ||
            !terminated(p.activity, sizeof(p.activity)))
            return false;
        for (double v : p.camera_pose)
            if (!std::isfinite(v))
                return false;
        for (float v : {p.playhead_s, p.duration_s})
            if (!std::isfinite(v) || v < 0.0f || v > kCollabTimelineMaxSeconds)
                return false;
        if ((p.timeline_flags & ~kPeerTlKnown) != 0)
            return false;
        CollabPeer& q = snap.peers[i];
        q.peer_id = p.peer_id;
        q.role = p.role;
        q.flags = p.flags;
        q.color_rgba = p.color_rgba;
        q.selected_uid = p.selected_uid;
        q.dragging_uid = p.dragging_uid;
        q.follow_peer_id = p.follow_peer_id;
        for (std::size_t c = 0; c < 7; ++c)
            q.camera[c] = p.camera_pose[c];
        std::memcpy(q.name, p.name, sizeof(q.name));
        std::memcpy(q.activity, p.activity, sizeof(q.activity));
        q.playhead_s = p.playhead_s;
        q.duration_s = p.duration_s;
        q.timeline_flags = p.timeline_flags;
    }
    snap.sequence = h.sequence;
    snap.state = h.state;
    snap.mode = h.mode;
    snap.local_peer_id = h.local_peer_id;
    snap.local_role = h.local_role;
    snap.default_role = h.default_role;
    snap.flags = h.flags;
    snap.follow_peer_id = h.follow_peer_id;
    snap.peer_count = h.peer_count;
    std::memcpy(snap.room_code, h.room_code, sizeof(snap.room_code));
    std::memcpy(snap.notice, h.notice, sizeof(snap.notice));
    out = snap;
    return true;
}

// Room code chunks for kCollabOpJoin (pose[1..4]; pose[5..6] stay 0): the
// trimmed text (a room code such as "DOLLY-7K4M9P" / "7k4m9p", or a LAN
// "host:port" such as "192.168.100.200:47830"), 1..24 printable ASCII bytes,
// NUL-padded to 24 bytes and packed as four exact little-endian 48-bit
// integers (byte i of a chunk at bit 8 * i). Python:
//   bytes(b"".join(int(c).to_bytes(6, "little") for c in chunks)).rstrip(b"\0")
// False leaves `out` zero.
constexpr std::size_t kCollabCodeChunks = 4, kCollabCodeChunkBytes = 6;
constexpr std::size_t kCollabCodeMaxBytes = kCollabCodeChunks * kCollabCodeChunkBytes;
static_assert(kCollabCodeMaxBytes == 24, "Locked with dolly/editor_wire.py: 4 x 6-byte chunks");
inline bool encode_room_code_chunks(const char* code, double out[kCollabCodeChunks]) noexcept {
    for (std::size_t c = 0; c < kCollabCodeChunks; ++c)
        out[c] = 0.0;
    if (!code)
        return false;
    std::size_t length = std::strlen(code);
    while (length && (*code == ' ' || *code == '\t')) {
        ++code;
        --length;
    }
    while (length && (code[length - 1] == ' ' || code[length - 1] == '\t'))
        --length;
    if (!length || length > kCollabCodeMaxBytes)
        return false;
    unsigned char bytes[kCollabCodeMaxBytes]{};
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char ch = static_cast<unsigned char>(code[i]);
        if (ch < 0x21 || ch > 0x7E)
            return false;
        bytes[i] = ch;
    }
    for (std::size_t c = 0; c < kCollabCodeChunks; ++c) {
        std::uint64_t chunk = 0;
        for (std::size_t b = 0; b < kCollabCodeChunkBytes; ++b)
            chunk |= std::uint64_t(bytes[c * kCollabCodeChunkBytes + b]) << (8 * b);
        out[c] = double(chunk);
    }
    return true;
}
// The inverse (tests, logs): false on a non-integral, negative or > 2^48
// chunk. `text` receives up to 24 bytes plus a NUL.
inline bool decode_room_code_chunks(const double chunks[kCollabCodeChunks], char* text,
                                    std::size_t size) noexcept {
    if (!text || size < kCollabCodeMaxBytes + 1)
        return false;
    std::memset(text, 0, size);
    for (std::size_t c = 0; c < kCollabCodeChunks; ++c) {
        const double v = chunks[c];
        if (!std::isfinite(v) || v < 0 || v >= 281474976710656.0 || v != std::floor(v))
            return false;
        const std::uint64_t chunk = std::uint64_t(v);
        for (std::size_t b = 0; b < kCollabCodeChunkBytes; ++b)
            text[c * kCollabCodeChunkBytes + b] = char((chunk >> (8 * b)) & 0xFF);
    }
    return true;
}

// Display name / passcode chunks for kCollabOpSetDisplayName and
// kCollabOpSetPasscode (pose[1..4]; pose[5..6] stay 0): the trimmed text,
// 0..24 printable ASCII bytes (0x20..0x7E, inner spaces kept), packed exactly
// like a room code. An empty text packs four zero chunks and is refused
// unless `allow_empty` (the passcode's Clear). False leaves `out` zero.
inline bool encode_collab_code_chunks(const char* text, double out[kCollabCodeChunks],
                                      bool allow_empty = false) noexcept {
    for (std::size_t c = 0; c < kCollabCodeChunks; ++c)
        out[c] = 0.0;
    if (!text)
        return false;
    std::size_t length = std::strlen(text);
    while (length && (*text == ' ' || *text == '\t')) {
        ++text;
        --length;
    }
    while (length && (text[length - 1] == ' ' || text[length - 1] == '\t'))
        --length;
    if (!length)
        return allow_empty;
    if (length > kCollabCodeMaxBytes)
        return false;
    unsigned char bytes[kCollabCodeMaxBytes]{};
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch < 0x20 || ch > 0x7E)
            return false;
        bytes[i] = ch;
    }
    for (std::size_t c = 0; c < kCollabCodeChunks; ++c) {
        std::uint64_t chunk = 0;
        for (std::size_t b = 0; b < kCollabCodeChunkBytes; ++b)
            chunk |= std::uint64_t(bytes[c * kCollabCodeChunkBytes + b]) << (8 * b);
        out[c] = double(chunk);
    }
    return true;
}
// The inverse with the text rules enforced: exact 48-bit chunks holding
// printable ASCII followed only by NUL padding (no leading / trailing space).
// `text` receives up to 24 bytes plus a NUL; an empty text is valid here.
inline bool decode_collab_code_chunks(const double chunks[kCollabCodeChunks], char* text,
                                      std::size_t size) noexcept {
    if (!decode_room_code_chunks(chunks, text, size))
        return false;
    std::size_t length = 0;
    while (length < kCollabCodeMaxBytes && text[length])
        ++length;
    for (std::size_t i = length; i < kCollabCodeMaxBytes; ++i)
        if (text[i])
            return false;
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch < 0x20 || ch > 0x7E)
            return false;
    }
    return !length || (text[0] != ' ' && text[length - 1] != ' ');
}

// 0xRRGGBBAA -> r, g, b, a bytes (a 0 alpha reads as opaque).
struct CollabRgba {
    std::uint8_t r, g, b, a;
};
inline CollabRgba collab_color(std::uint32_t rgba) noexcept {
    CollabRgba c{std::uint8_t(rgba >> 24), std::uint8_t(rgba >> 16), std::uint8_t(rgba >> 8),
                 std::uint8_t(rgba)};
    if (!c.a)
        c.a = 255;
    return c;
}
} // namespace dolly
