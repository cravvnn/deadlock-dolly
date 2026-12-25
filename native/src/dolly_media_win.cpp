#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <string>
#include "dolly_media.hpp"
#include "dolly_editor.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_optical_sampler.hpp"
#include "dolly_optical_still_wire.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_video.hpp"
#include "dolly_reshade.hpp"
#include "dolly_sound_capture.hpp"
#include "dolly_shutter.hpp"

namespace dolly {
namespace {
std::atomic<ULONGLONG> session_seen{0};
constexpr ULONGLONG kRecordingDisconnectGraceMs = 30000;
std::atomic<ULONGLONG> disconnected_since{0};
std::atomic<bool> session_detached{true};
HANDLE mapping = nullptr;
unsigned char* memory = nullptr;
std::wstring mapping_name;
ULONGLONG next_open = 0, next_status = 0;
std::uint32_t accepted = 0, publication = 0, command_error = 0, optical_accepted = 0;
wchar_t command_message[384]{};
constexpr unsigned kUiSilenceWindowMs = 250;
bool video_active() noexcept {
    const auto state = video::status().state;
    return state == video::State::starting || state == video::State::recording ||
           state == video::State::finalizing;
}

std::uint32_t sequence(std::size_t offset) noexcept {
    return static_cast<std::uint32_t>(
        InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(memory + offset), 0, 0));
}
template <std::size_t N> void copy_text(char16_t (&out)[N], const wchar_t* text) noexcept {
    static_assert(sizeof(wchar_t) == 2, "Windows UTF-16 paths");
    if (!text)
        return;
    const auto count = std::min<std::size_t>(wcsnlen(text, N), N - 1);
    std::memcpy(out, text, count * 2);
    out[count] = 0;
}
void reject(const wchar_t* message) noexcept {
    command_error = 1;
    wcsncpy(command_message, message, 383);
    command_message[383] = 0;
}
void close_mapping() noexcept {
    session_detached.store(true, std::memory_order_release);
    if (memory)
        UnmapViewOfFile(memory);
    if (mapping)
        CloseHandle(mapping);
    memory = nullptr;
    mapping = nullptr;
    mapping_name.clear();
    accepted = publication = command_error = 0;
    command_message[0] = 0;
    next_open = next_status = 0;
}
template <std::size_t N> bool terminated_n(const char16_t (&text)[N]) noexcept {
    for (std::size_t i = 0; i < N; ++i)
        if (text[i] == 0)
            return true;
    return false;
}
bool terminated(const char16_t* text) noexcept {
    for (unsigned i = 0; i < 1024; ++i)
        if (text[i] == 0)
            return true;
    return false;
}
bool validate_paired_aov(const MediaAovCommand& candidate, std::uint32_t expected_sequence,
                         MediaAovCommand& out, bool& invalid) noexcept {
    out = {};
    invalid = false;
    bool any_nonzero = false;
    const auto* raw = reinterpret_cast<const unsigned char*>(&candidate);
    for (std::size_t i = 0; i < sizeof(candidate); ++i) {
        if (raw[i] != 0) {
            any_nonzero = true;
            break;
        }
    }
    if (!any_nonzero)
        return false;
    const bool valid_tile = candidate.tile_size == 0 || candidate.tile_size == 32 ||
                            candidate.tile_size == 64 || candidate.tile_size == 128 ||
                            candidate.tile_size == 256;
    const bool valid_exposure =
        std::isfinite(candidate.exposure_scale) && candidate.exposure_scale >= 0.0f;
    const bool valid_shutter_profile = candidate.reserved[0] <= 2u;
    const bool valid_odt_mode = candidate.reserved[1] <= 3u;
    const bool valid_lut_shaper = candidate.reserved[2] <= 2u;
    const bool valid_crypto_ranks = candidate.reserved[3] == 0u || candidate.reserved[3] == 6u;
    if (std::memcmp(candidate.magic, "DLYAOV01", 8) != 0 || candidate.abi != kMediaAovAbi ||
        candidate.sequence != expected_sequence || (candidate.aov_mask & ~aov::kMaskAllValid) != 0 ||
        (candidate.flags & ~aov::kFlagAllValid) != 0 || candidate.tap_mode > aov::kTapModeMax ||
        candidate.compression > aov::kCompressionMax || !valid_tile || !valid_exposure ||
        !valid_shutter_profile || !valid_odt_mode || !valid_lut_shaper ||
        !valid_crypto_ranks || !terminated_n(candidate.aov_dir)) {
        invalid = true;
        return false;
    }
    out = candidate;
    return true;
}
void consume() noexcept {
    const auto before = sequence(8);
    if (!before || (before & 1) || before == accepted)
        return;
    MediaCommand command{};
    MediaAovCommand raw_aov{};
    std::memcpy(&command, memory, sizeof(command));
    std::memcpy(&raw_aov, memory + kMediaAovOffset, sizeof(raw_aov));
    MemoryBarrier();
    if (sequence(8) != before || command.sequence != before)
        return;
    accepted = before;
    command_error = 0;
    command_message[0] = 0;
    if (std::memcmp(command.magic, "DLYMED01", 8) || command.abi != kMediaAbi ||
        ((command.reserved >> 7) & 7u) > 6u ||
        (command.command != 1 && (command.reserved >> 16) != 0) || !terminated(command.path) ||
        !terminated(command.config_path) || !terminated(command.ffmpeg_path) ||
        command.encoder > static_cast<std::uint32_t>(video::Encoder::ffmpeg) ||
        command.codec > static_cast<std::uint32_t>(video::Codec::lossless) ||
        command.quality > 63) {
        reject(L"Media protocol differs from this Dolly build.");
        return;
    }
    const auto samples_code = (command.reserved >> 11) & 7u;
    const auto angle_code = (command.reserved >> 14) & 3u;
    if (samples_code > 4 || angle_code > 2 || (angle_code && !samples_code) ||
        (samples_code && (command.command != 1 || !(command.reserved & 1u) ||
                          (command.reserved & 64u)))) {
        reject(L"Media protocol differs from this Dolly build.");
        return;
    }
    MediaAovCommand aov_cmd{};
    bool aov_invalid = false;
    const bool has_aov = validate_paired_aov(raw_aov, before, aov_cmd, aov_invalid);
    if (aov_invalid) {
        reject(L"Media AOV protocol differs from this Dolly build.");
        return;
    }
    const auto path = reinterpret_cast<const wchar_t*>(command.path);
    const auto config = reinterpret_cast<const wchar_t*>(command.config_path);
    const auto ffmpeg = reinterpret_cast<const wchar_t*>(command.ffmpeg_path);
    switch (command.command) {
    case 1: {
        const auto editor = editor_snapshot();
        if (!editor.enabled || !editor.ready) {
            reject(L"Open a local replay and connect the native editor before recording.");
            break;
        }
        video::Options options;
        options.path = path;
        options.ffmpeg = ffmpeg;
        options.fps = command.fps;
        options.bitrate = command.bitrate;
        options.quality = command.quality;
        options.preset = command.preset;
        options.encoder = static_cast<video::Encoder>(command.encoder);
        options.codec = static_cast<video::Codec>(command.codec);
        options.fixed_step = (command.reserved & 1u) != 0;
        options.depth = (command.reserved & 2u) != 0;
        options.depth_exr = (command.reserved & 4u) != 0;
        options.shot_only = (command.reserved & 8u) != 0;
        options.white_clear = (command.reserved & 16u) != 0;
        options.camera_track = (command.reserved & 32u) != 0;
        options.camera_only = (command.reserved & 64u) != 0;
        options.plate = static_cast<video::Plate>((command.reserved >> 7) & 7u);
        options.clean_world_plate = (command.reserved & 1024u) != 0;
        options.max_frames = command.reserved >> 16;
        options.shutter_samples = shutter::samples_from_code(samples_code);
        options.shutter_angle_deg = float(shutter::angle_from_code(angle_code));
        if (has_aov) {
            options.aov_mask = aov_cmd.aov_mask;
            options.aov_flags = aov_cmd.flags;
            options.aov_tap_mode = aov_cmd.tap_mode;
            options.aov_compression = aov_cmd.compression;
            options.aov_exposure_scale = aov_cmd.exposure_scale;
            options.aov_tile_size = aov_cmd.tile_size;
            options.shutter_profile = aov_cmd.reserved[0];
            options.odt_mode = aov_cmd.reserved[1];
            options.lut_shaper = aov_cmd.reserved[2];
            options.shutter_linear = (aov_cmd.flags & aov::kFlagLinearShutter) != 0;
            options.shutter_centered = (aov_cmd.flags & aov::kFlagCenteredShutter) != 0;
            options.aov_crypto_ranks = aov_cmd.reserved[3];
            options.aov_dir = reinterpret_cast<const wchar_t*>(aov_cmd.aov_dir);
        }
        if (!video::start(options)) {
            const auto state = video::status();
            reject(state.error[0] ? state.error
                                  : L"A recording is already active or its settings are invalid.");
        }
        break;
    }
    case 2:
        video::stop(false);
        break;
    case 3:
        video::stop(true);
        break;
    case 4:
        if (!reshade_initialize_async(path, config))
            reject(L"ReShade could not load. Check the ReShade status for details.");
        break;
    case 5:
        reshade_set_enabled(false);
        break;
    case 6:
        if (!reshade_request_overlay(!(reshade_overlay_open() || reshade_overlay_pending())))
            reject(L"Load a compatible ReShade runtime before opening its menu.");
        break;
    case 7:
        if (!sound_capture_start(path)) {
            wchar_t detail[384]{};
            MultiByteToWideChar(CP_UTF8, 0, sound_capture_error(), -1, detail, 383);
            reject(detail[0] ? detail : L"Could not start source-audio capture.");
        }
        break;
    case 8:
        sound_capture_stop();
        break;
    case 9:
        if (!sound_silence_ui_voices(kUiSilenceWindowMs))
            reject(L"The sound hooks are unavailable; the replay pause cue will still play.");
        break;
    case 10: {
        const bool arm = has_aov && aov_cmd.aov_mask != 0;
        const std::uint32_t tap_mode = has_aov ? aov_cmd.tap_mode : aov::kTapModeAuto;
        const bool req_proof = !has_aov || ((aov_cmd.flags & aov::kFlagRequireHdrProof) != 0);
        hdr_tap::set_probe_armed(arm, tap_mode, req_proof);
        break;
    }
    default:
        reject(L"Unknown native media command.");
        break;
    }
}
void consume_optical_still() noexcept {
    if (!memory)
        return;
    const std::size_t off = optical_still_wire::kOffset;
    const auto first = sequence(off + 8);
    if ((first & 1u) != 0u || first == 0u || first == optical_accepted)
        return;
    optical_still_wire::Wire w{};
    std::memcpy(&w, memory + off, sizeof(w));
    MemoryBarrier();
    if (first != sequence(off + 8))
        return;
    optical_accepted = first;
    if (auto cfg = optical_still_wire::decode(w))
        optical_sampler::publish_config(*cfg);
    else
        optical_sampler::clear_config();
}

void publish() noexcept {
    const auto video_state = video::status();
    const auto reshade = reshade_status();
    MediaStatus status{};
    std::memcpy(status.magic, "DLYMDS01", 8);
    publication += 2;
    if (!publication)
        publication = 2;
    status.sequence = publication;
    status.abi = kMediaAbi;
    status.ack = accepted;
    status.command_error = command_error;
    status.video_state = static_cast<std::uint32_t>(video_state.state);
    status.fps = video_state.fps;
    status.width = video_state.width;
    status.height = video_state.height;
    status.frames_written = video_state.frames_written;
    status.frames_dropped = video_state.frames_dropped;
    status.duration_100ns = video_state.duration_100ns;
    status.video_first_qpc = video_state.first_qpc;
    status.qpc_frequency = video_state.qpc_frequency;
    status.video_error = video_state.error_code;
    status.reshade_state = reshade.failed
                               ? 3
                               : (reshade.loading || (reshade.enabled && !reshade.available)
                                      ? 1
                                      : (reshade.available && reshade.enabled ? 2 : 0));
    status.reshade_open = reshade.overlay_open;
    copy_text(status.video_message, video_state.error);
    wchar_t message[384]{};
    MultiByteToWideChar(CP_UTF8, 0, reshade.message, -1, message, 383);
    copy_text(status.reshade_message, message);
    copy_text(status.command_message, command_message);
    auto* slot = reinterpret_cast<volatile LONG*>(memory + kMediaStatusOffset + 8);
    InterlockedExchange(slot, static_cast<LONG>(publication - 1));
    std::memcpy(memory + kMediaStatusOffset, &status, 8);
    std::memcpy(memory + kMediaStatusOffset + 12,
                reinterpret_cast<const unsigned char*>(&status) + 12, sizeof(status) - 12);
    InterlockedExchange(slot, static_cast<LONG>(publication));

    // Publish additive DLYAOS01 HDR tap / AOV status block in the free status tail.
    const auto tap = hdr_tap::status();
    std::uint64_t exr_written = 0, exr_failed = 0;
    video::aov_exr_counts(exr_written, exr_failed);
    MediaAovStatus aov_status{};
    std::memcpy(aov_status.magic, "DLYAOS01", 8);
    aov_status.sequence = publication;
    aov_status.abi = kMediaAovStatusAbi;
    aov_status.tap_state = tap.tap_state;
    aov_status.tap_width = tap.tap_width;
    aov_status.tap_height = tap.tap_height;
    aov_status.tap_format = tap.tap_format;
    aov_status.tap_point = tap.tap_point;
    aov_status.proven_hdr = tap.proven_hdr ? 1u : 0u;
    aov_status.has_non_finite = tap.has_non_finite ? 1u : 0u;
    aov_status.hooks_installed = tap.hooks_installed ? 1u : 0u;
    aov_status.tap_a_count = tap.tap_a_count;
    aov_status.tap_b_count = tap.tap_b_count;
    aov_status.scene_color_draws = tap.scene_color_draws;
    aov_status.exr_frames_written = exr_written;
    aov_status.exr_frames_failed = exr_failed;
    aov_status.max_luminance = tap.max_luminance;
    aov_status.fraction_gt_one = tap.fraction_gt_one;
    std::uint32_t crypto_ids = 0;
    bool crypto_overflow = false;
    player_capture::crypto_status(crypto_ids, crypto_overflow);
    aov_status.reserved[0] = crypto_ids;
    aov_status.reserved[1] = crypto_overflow ? 1u : 0u;
    aov_status.reserved[2] = video::shutter_linear_active() ? 1u : 0u;
    const auto opt_patched = optical_sampler::patched_cbv_count();
    aov_status.reserved[3] =
        static_cast<std::uint32_t>(opt_patched > 0xFFFFFFFFull ? 0xFFFFFFFFull : opt_patched);
    wchar_t aov_msg[192]{};
    MultiByteToWideChar(CP_UTF8, 0, tap.message, -1, aov_msg, 191);
    copy_text(aov_status.status_message, aov_msg);
    auto* aov_slot = reinterpret_cast<volatile LONG*>(memory + kMediaAovStatusOffset + 8);
    InterlockedExchange(aov_slot, static_cast<LONG>(publication - 1));
    std::memcpy(memory + kMediaAovStatusOffset, &aov_status, 8);
    std::memcpy(memory + kMediaAovStatusOffset + 12,
                reinterpret_cast<const unsigned char*>(&aov_status) + 12, sizeof(aov_status) - 12);
    InterlockedExchange(aov_slot, static_cast<LONG>(publication));
}
}

bool media_session_active() noexcept {
    // Capture is gated by the recording itself, not by the controller
    // heartbeat: a heartbeat gap while recording must not stop the take. Only
    // an explicit disconnect (or an expired grace) detaches the session.
    if (session_detached.load(std::memory_order_acquire))
        return false;
    if (video_active())
        return true;
    const auto seen = session_seen.load(std::memory_order_acquire);
    return seen && GetTickCount64() - seen < 2000;
}

void media_worker_tick(const wchar_t* session_name, bool connected) noexcept {
    try {
        const bool named = session_name && *session_name && wcsnlen(session_name, 256) != 256;
        if (!named) {
            disconnected_since.store(0, std::memory_order_release);
            session_seen.store(0, std::memory_order_release);
            hdr_tap::set_probe_armed(false, 0, true);
            optical_sampler::clear_config();
            optical_accepted = 0;
            video::stop(false);
            sound_capture_stop();
            reshade_set_enabled(false);
            close_mapping();
            return;
        }
        if (!connected) {
            const auto now = GetTickCount64();
            std::uint64_t unset = 0;
            disconnected_since.compare_exchange_strong(unset, now ? now : 1);
            const auto since = disconnected_since.load(std::memory_order_acquire);
            if (video_active() && since && now - since < kRecordingDisconnectGraceMs)
                return;
            disconnected_since.store(0, std::memory_order_release);
            session_seen.store(0, std::memory_order_release);
            hdr_tap::set_probe_armed(false, 0, true);
            optical_sampler::clear_config();
            optical_accepted = 0;
            video::stop(false);
            sound_capture_stop();
            reshade_set_enabled(false);
            close_mapping();
            return;
        }
        disconnected_since.store(0, std::memory_order_release);
        session_detached.store(false, std::memory_order_release);
        const auto now = GetTickCount64();
        session_seen.store(now, std::memory_order_release);
        if (!memory) {
            if (now < next_open)
                return;
            next_open = now + 100;
            mapping_name = std::wstring(session_name) + L".media";
            mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapping_name.c_str());
            if (!mapping)
                return;
            memory = static_cast<unsigned char*>(
                MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, kMediaMappingBytes));
            if (!memory) {
                CloseHandle(mapping);
                mapping = nullptr;
                return;
            }
        }
        const auto previous = accepted;
        consume();
        consume_optical_still();
        sound_capture_worker_tick();
        if (previous != accepted || now >= next_status) {
            next_status = now + 50;
            publish();
        }
    } catch (...) {
        session_seen.store(0, std::memory_order_release);
        hdr_tap::set_probe_armed(false, 0, true);
        optical_sampler::clear_config();
        optical_accepted = 0;
        video::stop(false);
        sound_capture_stop();
        reshade_set_enabled(false);
        close_mapping();
    }
}
}
