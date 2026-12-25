#pragma once
#include <cstddef>
#include <cstdint>

namespace dolly {
constexpr std::uint32_t kMediaAbi = 3;
constexpr std::size_t kMediaMappingBytes = 12288, kMediaStatusOffset = 8192;

// Additive seqlocked AOV command block placed inside the verified 2,000 B free
// tail (+6192..+8192) before kMediaStatusOffset without shifting any existing
// offset or breaking kMediaAbi == 3 compatibility.
constexpr std::size_t kMediaAovOffset = 6192;
constexpr std::uint32_t kMediaAovAbi = 1;

// Additive seqlocked AOV / HDR tap diagnostics status block placed inside the
// 1,696 B free status tail (+10592..+12288) after MediaStatus.
constexpr std::size_t kMediaAovStatusOffset = 10624;
constexpr std::uint32_t kMediaAovStatusAbi = 1;

namespace aov {
constexpr std::uint32_t kMaskBeautyHdr = 1u << 0;
constexpr std::uint32_t kMaskPlayersHdr = 1u << 1;
constexpr std::uint32_t kMaskNormalWs = 1u << 2;
constexpr std::uint32_t kMaskNormalDepth = 1u << 3;
constexpr std::uint32_t kMaskEmission = 1u << 4;
constexpr std::uint32_t kMaskShadows = 1u << 5;
constexpr std::uint32_t kMaskDepthExrZip = 1u << 6;
constexpr std::uint32_t kMaskMultiPart = 1u << 7;
constexpr std::uint32_t kMaskCryptoHero = 1u << 8;
constexpr std::uint32_t kMaskCryptoObject = 1u << 9;
constexpr std::uint32_t kMaskCryptoMaterial = 1u << 10;
constexpr std::uint32_t kMaskCryptoAny = kMaskCryptoHero | kMaskCryptoObject | kMaskCryptoMaterial;
constexpr std::uint32_t kMaskAllValid = 0x7FFu;

constexpr std::uint32_t kFlagRequireHdrProof = 1u << 0;
constexpr std::uint32_t kFlagWriteExposureMeta = 1u << 1;
constexpr std::uint32_t kFlagTiledExr = 1u << 2;
constexpr std::uint32_t kFlagDecodeNormalWs = 1u << 3;
constexpr std::uint32_t kFlagProbeOnly = 1u << 4;
constexpr std::uint32_t kFlagLinearShutter = 1u << 5;
constexpr std::uint32_t kFlagCenteredShutter = 1u << 6;
constexpr std::uint32_t kFlagPreTonemapPostFx = 1u << 7;
constexpr std::uint32_t kFlagAllValid = 0xFFu;

constexpr std::uint32_t kTapModeAuto = 0;          // Prefer Tap B (post-TAA), fallback Tap A
constexpr std::uint32_t kTapModeTapAOnly = 1;      // Pre-post scene linear before TAA/upscaling
constexpr std::uint32_t kTapModeTapBPreferred = 2; // Post-TAA pre-tonemap preferred
constexpr std::uint32_t kTapModeMax = 2;

constexpr std::uint32_t kCompressionNone = 0;
constexpr std::uint32_t kCompressionZip = 1;
constexpr std::uint32_t kCompressionZips = 2;
constexpr std::uint32_t kCompressionPiz = 3;
constexpr std::uint32_t kCompressionMax = 3;

constexpr std::uint32_t kTapStateIdle = 0;
constexpr std::uint32_t kTapStateArmed = 1;
constexpr std::uint32_t kTapStateTapAReady = 2;
constexpr std::uint32_t kTapStateTapBReady = 3;
constexpr std::uint32_t kTapStateMissed = 4;
constexpr std::uint32_t kTapStateFailedProof = 5;
}  // namespace aov

#pragma pack(push, 1)
struct MediaCommand {
    char magic[8];
    // reserved: flags in bits0..5, hard video frame limit in bits16..31 (0
    // unlimited). Bit5 requests camera metadata; bit6 selects camera-only
    // capture (no video). Bits7..15 carry plate, clean_world_plate, and shutter.
    // encoder/codec/quality/preset select the FFmpeg backend/rate control.
    std::uint32_t sequence, abi, command, fps, bitrate, reserved;
    std::uint32_t encoder, codec, quality, preset;
    char16_t path[1024], config_path[1024], ffmpeg_path[1024];
};
struct MediaAovCommand {
    char magic[8];          // "DLYAOV01"
    std::uint32_t sequence; // Matches MediaCommand::sequence for atomic pairing
    std::uint32_t abi;      // kMediaAovAbi (1)
    std::uint32_t aov_mask; // Bitmask of requested AOV passes (aov::kMask*)
    std::uint32_t flags;    // Behavioral flags (aov::kFlag*)
    std::uint32_t tap_mode; // 0=Auto, 1=TapAOnly, 2=TapBPreferred
    std::uint32_t compression; // 0=None, 1=Zip, 2=Zips, 3=Piz
    float exposure_scale;   // Pinned mat_tonemap_force_scale (0 if unpinned)
    std::uint32_t tile_size;// 0=scanline, else EXR tile size (e.g. 64 or 128)
    // reserved[0]=shutter_profile, [1]=odt_mode, [2]=lut_shaper, [3]=crypto_ranks (0 or 6)
    std::uint32_t reserved[8];
    char16_t aov_dir[476];  // Absolute Windows directory for EXR AOV output
};
struct MediaStatus {
    char magic[8];
    std::uint32_t sequence, abi, ack, command_error, video_state, fps, width, height, reshade_state,
        reshade_open;
    std::uint64_t frames_written, frames_dropped, duration_100ns;
    std::uint32_t video_error, reshade_error;
    char16_t video_message[384], reshade_message[384], command_message[384];
    std::uint64_t video_first_qpc, qpc_frequency;
};
struct MediaAovStatus {
    char magic[8];             // "DLYAOS01"
    std::uint32_t sequence;    // Seqlock sequence (even = stable)
    std::uint32_t abi;         // kMediaAovStatusAbi (1)
    std::uint32_t tap_state;   // aov::kTapState*
    std::uint32_t tap_width;
    std::uint32_t tap_height;
    std::uint32_t tap_format;  // DXGI_FORMAT (10 = R16G16B16A16_FLOAT)
    std::uint32_t tap_point;   // 0=none, 1=TapA, 2=TapB
    std::uint32_t proven_hdr;  // 1 when runtime >1.0 finite radiance proof succeeded
    std::uint32_t has_non_finite;
    std::uint32_t hooks_installed;
    std::uint64_t tap_a_count;
    std::uint64_t tap_b_count;
    std::uint64_t scene_color_draws;
    std::uint64_t exr_frames_written;
    std::uint64_t exr_frames_failed;
    float max_luminance;
    float fraction_gt_one;
    // reserved[0]=crypto_unique_ids, [1]=crypto_overflow, [2]=shutter_linear_active,
    // [3]=optical_patched_cbvs (local in-process counter for tiled/optical stills)
    std::uint32_t reserved[8];
    char16_t status_message[192];
};
#pragma pack(pop)
static_assert(sizeof(MediaCommand) == 6192, "Python media command layout");
static_assert(sizeof(MediaAovCommand) == 1024, "Python DLYAOV01 layout");
static_assert(kMediaAovOffset >= sizeof(MediaCommand) &&
                  kMediaAovOffset + sizeof(MediaAovCommand) <= kMediaStatusOffset,
              "DLYAOV01 fits 2000 B media tail");
static_assert(sizeof(MediaStatus) == 2400, "Python media status layout");
static_assert(offsetof(MediaStatus, frames_written) == 48, "Python media counter offset");
static_assert(kMediaStatusOffset + sizeof(MediaStatus) <= kMediaMappingBytes,
              "Media status fits mapping");
static_assert(sizeof(MediaAovStatus) == 512, "Python DLYAOS01 layout");
static_assert(kMediaAovStatusOffset >= kMediaStatusOffset + sizeof(MediaStatus) &&
                  kMediaAovStatusOffset + sizeof(MediaAovStatus) <= kMediaMappingBytes,
              "DLYAOS01 fits media status tail");
bool media_session_active() noexcept;
void media_worker_tick(const wchar_t* session_name, bool connected) noexcept;
}
