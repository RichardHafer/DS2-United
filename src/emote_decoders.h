// Dead Space 2 United by Richard Hafer.
#pragma once
// OGG and MP3 for the emote music. The decoders are vendored single files (third_party/stb_vorbis,
// third_party/dr_libs); emote_decoders.inc compiles them at the very end of coop_plugin.cpp, so
// their internal macros never reach the plugin code. Without the files both report "not built in".
#include <string>
#include "coop_emote_audio.h"

namespace emote_decode {
bool HaveVorbis();
bool HaveMp3();
bool HaveFlac();
bool Vorbis(const uint8_t* data, size_t size, coop_emote_audio::Pcm& out, std::string& error);
bool Mp3(const uint8_t* data, size_t size, coop_emote_audio::Pcm& out, std::string& error);
bool Flac(const uint8_t* data, size_t size, coop_emote_audio::Pcm& out, std::string& error);
}  // namespace emote_decode
