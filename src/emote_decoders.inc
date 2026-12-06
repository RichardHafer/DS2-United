// Dead Space 2 United by Richard Hafer.
// The decoders behind emote_decoders.h. Included last in coop_plugin.cpp: stb_vorbis defines
// short generic macros, and nothing after this file can see them.
#include <cstdlib>

#if __has_include(<stb_vorbis/stb_vorbis.c>)
#define EMOTE_VORBIS 1
#pragma warning(push, 0)
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include <stb_vorbis/stb_vorbis.c>
#pragma warning(pop)
#else
#define EMOTE_VORBIS 0
#endif

#if __has_include(<dr_libs/dr_mp3.h>)
#define EMOTE_MP3 1
#pragma warning(push, 0)
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include <dr_libs/dr_mp3.h>
#pragma warning(pop)
#else
#define EMOTE_MP3 0
#endif

#if __has_include(<dr_libs/dr_flac.h>)
#define EMOTE_FLAC 1
#pragma warning(push, 0)
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#include <dr_libs/dr_flac.h>
#pragma warning(pop)
#else
#define EMOTE_FLAC 0
#endif

// coop_plugin.cpp declares these inside its unnamed namespace (emote_decoders.h comes in through
// runtime_coop.inc), so they are defined in it as well.
namespace {
namespace emote_decode {
// Interleaved 16 bit of any channel count into mono or stereo.
bool Take(const int16_t* in, size_t count, int channels, int rate, coop_emote_audio::Pcm& out, std::string& error) {
    if (!in || !count || channels < 1 || rate < 4000 || rate > 192000) { error = "decoder gave no usable samples"; return false; }
    out = coop_emote_audio::Pcm{};
    out.rate = static_cast<unsigned>(rate);
    out.channels = channels == 1 ? 1u : 2u;
    out.samples.resize(count * out.channels);
    if (channels <= 2) {
        std::memcpy(out.samples.data(), in, out.samples.size() * sizeof(int16_t));
        return true;
    }
    const float k = 1.0f / (1.0f + 0.5f * static_cast<float>(channels - 2));
    for (size_t f = 0; f < count; ++f) {
        const int16_t* p = in + f * static_cast<size_t>(channels);
        float l = p[0], r = p[1];
        for (int c = 2; c < channels; ++c) { l += p[c] * 0.5f; r += p[c] * 0.5f; }
        out.samples[f * 2] = coop_emote_audio::Clamp16(l * k);
        out.samples[f * 2 + 1] = coop_emote_audio::Clamp16(r * k);
    }
    return true;
}

bool HaveVorbis() { return EMOTE_VORBIS != 0; }
bool HaveMp3() { return EMOTE_MP3 != 0; }
bool HaveFlac() { return EMOTE_FLAC != 0; }

bool Vorbis(const uint8_t* data, size_t size, coop_emote_audio::Pcm& out, std::string& error) {
#if EMOTE_VORBIS
    if (size > 0x7FFFFFFF) { error = "file too large"; return false; }
    int channels = 0, rate = 0;
    short* pcm = nullptr;
    const int got = stb_vorbis_decode_memory(data, static_cast<int>(size), &channels, &rate, &pcm);
    if (got <= 0 || !pcm) {
        if (pcm) std::free(pcm);
        error = "stb_vorbis could not decode it";
        return false;
    }
    const bool ok = Take(pcm, static_cast<size_t>(got), channels, rate, out, error);
    std::free(pcm);
    return ok;
#else
    (void)data;
    (void)size;
    (void)out;
    error = "OGG decoder not built in (third_party/stb_vorbis/stb_vorbis.c missing at build time)";
    return false;
#endif
}

bool Mp3(const uint8_t* data, size_t size, coop_emote_audio::Pcm& out, std::string& error) {
#if EMOTE_MP3
    drmp3_config config{};
    drmp3_uint64 got = 0;
    drmp3_int16* pcm = drmp3_open_memory_and_read_pcm_frames_s16(data, size, &config, &got, nullptr);
    if (!pcm || !got) {
        if (pcm) drmp3_free(pcm, nullptr);
        error = "dr_mp3 could not decode it";
        return false;
    }
    const bool ok = Take(pcm, static_cast<size_t>(got), static_cast<int>(config.channels), static_cast<int>(config.sampleRate), out, error);
    drmp3_free(pcm, nullptr);
    return ok;
#else
    (void)data;
    (void)size;
    (void)out;
    error = "MP3 decoder not built in (third_party/dr_libs/dr_mp3.h missing at build time)";
    return false;
#endif
}
bool Flac(const uint8_t* data, size_t size, coop_emote_audio::Pcm& out, std::string& error) {
#if EMOTE_FLAC
    unsigned int channels = 0, rate = 0;
    drflac_uint64 frameCount = 0;
    drflac_int16* pcm = drflac_open_memory_and_read_pcm_frames_s16(data, size, &channels, &rate, &frameCount, nullptr);
    if (!pcm || !frameCount) {
        if (pcm) drflac_free(pcm, nullptr);
        error = "dr_flac could not decode it";
        return false;
    }
    const bool ok = Take(pcm, static_cast<size_t>(frameCount), static_cast<int>(channels), static_cast<int>(rate), out, error);
    drflac_free(pcm, nullptr);
    return ok;
#else
    (void)data;
    (void)size;
    (void)out;
    error = "FLAC decoder not built in (third_party/dr_libs/dr_flac.h missing at build time)";
    return false;
#endif
}
}  // namespace emote_decode
}  // namespace
