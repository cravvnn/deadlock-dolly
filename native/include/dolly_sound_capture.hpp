#pragma once
#include <cstdint>

namespace dolly {
// Interface voices eligible for the pause/resume silence window. The game's
// replay pause cue does not live under one stable asset path, so the rule is the
// armed window itself: it is set only around Dolly's own pause/resume commands,
// and every voice started inside it is declined. Pure so the rule can be tested
// without the game's sound system.
inline bool ui_voice_silenced(std::uint64_t now_qpc, std::uint64_t until_qpc) noexcept {
    return until_qpc != 0 && now_qpc < until_qpc;
}
// Optional audio hooks. Caller supplies the result of the complete fingerprint
// check; otherwise all addresses require unique reviewed AOB matches.
bool sound_capture_install(void* module, bool exact) noexcept;
bool sound_capture_available() noexcept;
// Redirect the engine movie recorder's GetFramerate accessor to the current
// host_framerate while a Dolly fixed-step take is active. The recorder keeps
// writing its WAV at the requested movie fps, while the engine advances at the
// fixed-step rate, so the WAV is frame-locked to the slow-motion video.
// Immutable reviewed recorder layouts. Secondary RTTI tables are resolved
// independently; their relative order can change between builds.
struct MovieAudioLayout { std::uintptr_t table, host_cvar, recorder, audio_table, float_accessor; };
inline constexpr MovieAudioLayout movie_audio_layout(bool season2, bool build6861 = false,
                                                     bool build6864 = false, bool build6866 = false,
                                                     bool build6905 = false,
                                                     bool build6912 = false,
                                                     bool build6913 = false,
                                                     bool build6915 = false) noexcept {
    // Build 6915: CMovieRecorder tables swapped order and relocated (0x4f8bf0/0x4f8c80),
    // host_framerate shifted -0x20 (0x8b5fa8), recorder and float accessor kept their 6913 RVAs.
    if (build6915) return {0x4f8bf0, 0x8b5fa8, 0x5bb750, 0x4f8c80, 0x3b8f0};
    // Build 6913: CMovieRecorder tables, host_framerate registration and recorder kept their 6912 RVAs;
    // the ConVar float accessor shifted by -0x10.
    if (build6913) return {0x4f8ca8, 0x8b5fc8, 0x5bb750, 0x4f8c50, 0x3b8f0};
    // Build 6912: both CMovieRecorder RTTI tables moved (their order swapped); the
    // host_framerate registration and the recorder object kept their 6905 RVAs.
    if (build6912) return {0x4f8ca8, 0x8b5fc8, 0x5bb750, 0x4f8c50, 0x3b900};
    if (build6905) return {0x4f8bb0, 0x8b5fc8, 0x5bb750, 0x4f8c40, 0x3bb80};
    if (build6866) return {0x4f7978, 0x8b4f48, 0x5ba740, 0x4f7a08, 0x3bb30};
    if (build6864) return {0x4f68f8, 0x8b3f58, 0x5b9740, 0x4f6988, 0x3bb30};
    if (build6861) return {0x4f6950, 0x8b3f18, 0x5b9740, 0x4f6900, 0x3bb30};
    return season2 ? MovieAudioLayout{0x4f6950, 0x8b4f18, 0x5ba740, 0x4f6900, 0x3bb60}
                   : MovieAudioLayout{0x4f6890, 0x8b4dd8, 0x5ba5c0, 0x4f6920, 0x3bb60};
}
// The recorder's reviewed framerate accessor (movss xmm0,[rcx+0xf4]; ret) moved in builds 6866, 6905, 6912, 6913 and 6915.
inline constexpr std::uintptr_t movie_framerate_getter_rva(bool build6866 = false,
                                                           bool build6905 = false,
                                                           bool build6912 = false,
                                                           bool build6913 = false,
                                                           bool build6915 = false) noexcept {
    if (build6915) return 0xfdd80;
    if (build6913) return 0xfdd60;
    if (build6912) return 0xfdd70;
    if (build6905) return 0xfdfb0;
    return build6866 ? 0xfcab0 : 0xfc7c0;
}
// Reviewed read-only movie clock accessors behind the fixed-step sample map:
// the audio-stream time getter and the movie frame getter (mov rax,[rcx+0xd8]; ret).
struct MovieReaderRvas { std::uintptr_t time, frame; };
inline constexpr MovieReaderRvas movie_reader_rvas(bool build6866 = false,
                                                   bool build6905 = false,
                                                   bool build6912 = false,
                                                   bool build6913 = false,
                                                   bool build6915 = false) noexcept {
    if (build6915) return MovieReaderRvas{0xffb7c, 0xfdd70};
    if (build6913) return MovieReaderRvas{0xffb5c, 0xfdd50};
    if (build6912) return MovieReaderRvas{0xffb6c, 0xfdd60};
    if (build6905) return MovieReaderRvas{0xffdac, 0xfdfa0};
    return build6866 ? MovieReaderRvas{0xfe8ac, 0xfcaa0} : MovieReaderRvas{0xfe5bc, 0xfc7b0};
}
bool movie_audio_install(void* engine_module, void* sound_module = nullptr,
                         bool exact_pcm_pair = false, bool season2 = false, bool build6861 = false,
                         bool build6864 = false, bool build6866 = false,
                         bool build6905 = false, bool build6912 = false,
                         bool build6913 = false, bool build6915 = false) noexcept;
bool movie_audio_available() noexcept;
// The movie audio-stream clock is output-frame/fps, independent of replay
// speed. PCM writes are chunked; these sample windows intentionally are not.
struct MovieAudioSample {
    std::uint64_t take = 0, first = 0, end = 0, movie_frame = 0;
    std::uint32_t rate = 0;
    // Movie rate of the window and the movie frames it spans (motion blur, B-18:
    // one output frame spans S movie frames at fps x S).
    std::uint32_t movie_fps = 0, frames = 1;
};
// One output frame's window: movie frames [frame, frame + count) at movie rate `fps`.
inline bool movie_audio_span(std::uint64_t take, std::uint64_t frame, unsigned count, unsigned fps,
                             MovieAudioSample& sample) noexcept {
    sample = {};
    constexpr std::uint64_t rate = 44100;
    if (!take || !fps || fps > 10000 || !count || count > 128 ||
        frame >= (UINT64_MAX - fps) / rate - count)
        return false;
    sample = {take,
              (frame * rate + fps / 2) / fps,
              ((frame + count) * rate + fps / 2) / fps,
              frame,
              static_cast<unsigned>(rate),
              fps,
              count};
    return sample.end > sample.first;
}
inline bool movie_audio_frame(std::uint64_t take, std::uint64_t frame, unsigned fps,
                              MovieAudioSample& sample) noexcept {
    return movie_audio_span(take, frame, 1, fps, sample);
}
bool movie_audio_sample(MovieAudioSample& sample) noexcept;
void sound_capture_clock(std::int32_t tick, double engine_seconds) noexcept;
bool sound_capture_start(const wchar_t* csv_path) noexcept;
// Creates <csv_path> and <csv_path>.state.csv without overwriting (Windows
// HANDLEs). On failure no file this call created is left behind, so a retry on
// the same path can succeed.
bool sound_capture_open_outputs(const wchar_t* csv_path, void*& csv, void*& state_csv) noexcept;
void sound_capture_stop() noexcept;
void sound_capture_worker_tick() noexcept;
std::uint64_t sound_capture_dropped() noexcept;
const char* sound_capture_error() noexcept;
// Silences spoken-for UI voices briefly. Deadlock's replay pause/resume ping is a
// stock interface cue with no supported off switch, so Dolly arms this window
// immediately before its own pause/resume console commands and declines to start
// eligible interface voices inside it. Nothing else is affected: the hooks are
// installed only in Dolly sessions, the window expires on its own, and no game
// setting or file is written. Returns false when the hooks are unavailable.
bool sound_silence_ui_voices(unsigned milliseconds) noexcept;
bool sound_ui_silence_armed() noexcept;
}
