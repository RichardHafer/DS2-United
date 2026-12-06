// Dead Space 2 United by Richard Hafer.
#pragma once
// Pure logic of the emote music (runtime_coop_emote_audio.inc): the audio id, the WAV path,
// loop tags, the manifest, loop sync and drift, and who is heard how loud. No game memory
// and no audio device here.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace coop_emote_audio {

inline char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
inline bool SameText(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b)
        if (Lower(*a) != Lower(*b)) return false;
    return *a == *b;
}

// --- the audio id ---
// FNV-1a of the lower-case file name, folded with the file size. Partners need the same file
// under the same name; 0 means "no audio".
inline uint32_t AudioId(const char* name, uint64_t size) {
    uint32_t h = 0x811C9DC5u;
    for (const char* c = name; c && *c; ++c) {
        h ^= static_cast<uint8_t>(Lower(*c));
        h *= 0x01000193u;
    }
    for (int i = 0; i < 8; ++i) {
        h ^= static_cast<uint8_t>(size >> (i * 8));
        h *= 0x01000193u;
    }
    return h ? h : 1u;
}

// --- decoded sound ---
// Interleaved 16 bit, one or two channels.
struct Pcm {
    unsigned rate = 0, channels = 0;
    std::vector<int16_t> samples;
    size_t Frames() const { return channels ? samples.size() / channels : 0; }
    double Seconds() const { return rate ? static_cast<double>(Frames()) / rate : 0.0; }
};
inline uint32_t U32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }
inline uint16_t U16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline int16_t Clamp16(float v) {
    if (!(v == v)) return 0;
    return static_cast<int16_t>(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : static_cast<int>(std::lround(v)));
}
// One sample of a WAV frame as a float in -32768..32767.
inline float WavSample(const uint8_t* p, unsigned format, unsigned bits) {
    if (format == 3) { float f; std::memcpy(&f, p, 4); return f * 32767.0f; }
    switch (bits) {
    case 8: return (static_cast<float>(p[0]) - 128.0f) * 256.0f;
    case 16: return static_cast<float>(static_cast<int16_t>(U16(p)));
    case 24: { const int32_t v = (p[0] << 8 | p[1] << 16 | static_cast<int32_t>(static_cast<uint32_t>(p[2]) << 24)) >> 8; return static_cast<float>(v) / 256.0f; }
    default: return static_cast<float>(static_cast<int32_t>(U32(p))) / 65536.0f;
    }
}
// WAV with PCM 8/16/24/32 bit or float 32. Mono stays mono, more than two channels go down to stereo.
inline bool DecodeWav(const uint8_t* data, size_t size, Pcm& out, std::string& error) {
    out = Pcm{};
    if (size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) { error = "not a RIFF WAVE file"; return false; }
    unsigned format = 0, channels = 0, rate = 0, bits = 0;
    const uint8_t* body = nullptr;
    size_t bytes = 0;
    for (size_t at = 12; at + 8 <= size;) {
        const uint32_t length = U32(data + at + 4);
        const uint8_t* chunk = data + at + 8;
        const size_t room = size - at - 8;
        if (std::memcmp(data + at, "fmt ", 4) == 0 && length >= 16 && room >= 16) {
            format = U16(chunk);
            channels = U16(chunk + 2);
            rate = U32(chunk + 4);
            bits = U16(chunk + 14);
            if (format == 0xFFFE && length >= 40 && room >= 40) format = U16(chunk + 24);   // WAVE_FORMAT_EXTENSIBLE
        } else if (std::memcmp(data + at, "data", 4) == 0) {
            body = chunk;
            bytes = length < room ? length : room;
        }
        if (length > room) break;
        at += 8 + length + (length & 1);
    }
    if (!body || !channels || !rate) { error = "no fmt or data chunk"; return false; }
    if (!((format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) || (format == 3 && bits == 32))) {
        error = "unsupported WAV format (PCM 8/16/24/32 or float 32 only)";
        return false;
    }
    if (rate < 4000 || rate > 192000) { error = "sample rate out of range"; return false; }
    const unsigned step = bits / 8 * channels;
    const size_t frames = bytes / step;
    if (!frames) { error = "no samples"; return false; }
    out.rate = rate;
    out.channels = channels == 1 ? 1u : 2u;
    out.samples.resize(frames * out.channels);
    for (size_t f = 0; f < frames; ++f) {
        const uint8_t* p = body + f * step;
        if (channels == 1) { out.samples[f] = Clamp16(WavSample(p, format, bits)); continue; }
        // stereo, or the front pair of a surround file with the rest folded in at half
        float l = WavSample(p, format, bits), r = WavSample(p + bits / 8, format, bits);
        for (unsigned c = 2; c < channels; ++c) {
            const float v = WavSample(p + c * (bits / 8), format, bits) * 0.5f;
            l += v;
            r += v;
        }
        const float k = channels > 2 ? 1.0f / (1.0f + 0.5f * static_cast<float>(channels - 2)) : 1.0f;
        out.samples[f * 2] = Clamp16(l * k);
        out.samples[f * 2 + 1] = Clamp16(r * k);
    }
    return true;
}
// Glues an intro in front of the loop part when both share rate and channels; the loop then starts at the seam.
inline bool Join(const Pcm& intro, Pcm& loop, size_t& seam) {
    if (intro.rate != loop.rate || intro.channels != loop.channels || intro.samples.empty()) return false;
    seam = intro.Frames();
    loop.samples.insert(loop.samples.begin(), intro.samples.begin(), intro.samples.end());
    return true;
}

// --- loop tags ---
// LOOPSTART with LOOPLENGTH or LOOPEND (in sample frames) as Vorbis comments, the tags many
// game music files carry. The comment header sits in the first pages, so a scan of the start is enough.
struct LoopTags { bool found = false; uint64_t start = 0, length = 0; };
// One "NAME=digits" comment; the comment is length prefixed, so nothing after it is read.
inline bool CommentValue(const uint8_t* c, size_t n, const char* tag, uint64_t& value) {
    const size_t t = std::strlen(tag);
    if (n <= t + 1 || c[t] != '=') return false;
    for (size_t i = 0; i < t; ++i)
        if (Lower(static_cast<char>(c[i])) != Lower(tag[i])) return false;
    uint64_t v = 0;
    size_t digits = 0;
    for (size_t k = t + 1; k < n && c[k] >= '0' && c[k] <= '9' && digits < 18; ++k, ++digits) v = v * 10 + (c[k] - '0');
    if (!digits) return false;
    value = v;
    return true;
}
// Walks the Vorbis comment header (packet type 3) of an Ogg file.
inline LoopTags FindLoopTags(const uint8_t* data, size_t size) {
    LoopTags t;
    const size_t scan = size < (256u << 10) ? size : (256u << 10);
    static const uint8_t kHead[] = {3, 'v', 'o', 'r', 'b', 'i', 's'};
    size_t at = 0;
    while (at + sizeof(kHead) <= scan && std::memcmp(data + at, kHead, sizeof(kHead)) != 0) ++at;
    if (at + sizeof(kHead) + 4 > scan) return t;
    at += sizeof(kHead);
    const uint32_t vendor = U32(data + at);
    if (vendor > scan - at - 4) return t;
    at += 4 + vendor;
    if (at + 4 > scan) return t;
    const uint32_t count = U32(data + at);
    at += 4;
    uint64_t start = 0, length = 0, end = 0;
    bool haveStart = false, haveLength = false, haveEnd = false;
    for (uint32_t i = 0; i < count && i < 512 && at + 4 <= scan; ++i) {
        const uint32_t n = U32(data + at);
        at += 4;
        if (n > scan - at) break;   // runs over a page boundary or the scan: stop
        uint64_t v = 0;
        if (CommentValue(data + at, n, "LOOPSTART", v)) { start = v; haveStart = true; }
        else if (CommentValue(data + at, n, "LOOPLENGTH", v)) { length = v; haveLength = true; }
        else if (CommentValue(data + at, n, "LOOPEND", v)) { end = v; haveEnd = true; }
        at += n;
    }
    if (!haveStart) return t;
    // without LOOPLENGTH or LOOPEND the loop runs to the end of the file
    if (!haveLength) length = haveEnd && end > start ? end - start : 0;
    t.found = true;
    t.start = start;
    t.length = length;
    return t;
}
// The loop region in frames from what is known, checked against the file: [start, start + length).
struct Region { size_t start = 0, length = 0; const char* from = "whole file"; };
inline Region LoopRegion(size_t frames, int64_t columnStart, int64_t columnEnd, const LoopTags& tags, size_t seam) {
    Region r;
    r.length = frames;
    auto fit = [&](uint64_t s, uint64_t len, const char* from) {
        if (s >= frames) return false;
        if (!len || s + len > frames) len = frames - s;
        if (len < 64) return false;
        r.start = static_cast<size_t>(s);
        r.length = static_cast<size_t>(len);
        r.from = from;
        return true;
    };
    if (columnStart >= 0 && fit(static_cast<uint64_t>(columnStart), columnEnd > columnStart ? static_cast<uint64_t>(columnEnd - columnStart) : 0, "manifest columns")) return r;
    if (tags.found && fit(tags.start + seam, tags.length, "loop tags")) return r;
    if (seam && fit(seam, 0, "intro file")) return r;
    return r;
}

// --- the manifest (plugins\DS2United_emotes\emotes.tsv) ---
// Tab separated, '#' comments. A header line names the columns (with or without '#'); without one
// the order is name, label, category, mode, audio, volume. Unknown columns are skipped.
enum Mode : int8_t { kModeUnknown = -1, kOnce = 0, kLoop = 1, kIntroLoop = 2 };
struct Row {
    std::string id, label, audio, intro;
    int volume = 100, priority = 0;
    Mode mode = kModeUnknown;
    unsigned frames = 0, lengthMs = 0;
    int64_t loopStart = -1, loopEnd = -1;
    bool noAudio = false;   // audio column "-"
    int sync = -1;          // -1 auto, 0 off, k > 0 a fixed cycle count
};
inline std::string Trimmed(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '"')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '"')) --e;
    return s.substr(b, e - b);
}
inline std::vector<std::string> SplitTabs(const std::string& line) {
    std::vector<std::string> out;
    size_t at = 0;
    for (;;) {
        const size_t tab = line.find('\t', at);
        out.push_back(Trimmed(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at)));
        if (tab == std::string::npos) break;
        at = tab + 1;
    }
    return out;
}
inline Mode ParseMode(const std::string& v) {
    if (SameText(v.c_str(), "loop")) return kLoop;
    if (SameText(v.c_str(), "once") || SameText(v.c_str(), "oneshot") || SameText(v.c_str(), "one-shot")) return kOnce;
    if (SameText(v.c_str(), "intro+loop") || SameText(v.c_str(), "introloop") || SameText(v.c_str(), "intro_loop")) return kIntroLoop;
    return kModeUnknown;
}
enum Column { cNone, cId, cLabel, cAudio, cVolume, cMode, cIntro, cFrames, cLengthMs, cLoopStart, cLoopEnd, cPriority, cSync };
inline Column ColumnOf(const std::string& name) {
    const char* n = name.c_str();
    if (SameText(n, "id") || SameText(n, "name") || SameText(n, "state")) return cId;
    if (SameText(n, "label")) return cLabel;
    if (SameText(n, "audio") || SameText(n, "audio file") || SameText(n, "audio_file") || SameText(n, "audiofile") || SameText(n, "file")) return cAudio;
    if (SameText(n, "volume") || SameText(n, "vol")) return cVolume;
    if (SameText(n, "mode") || SameText(n, "loop")) return cMode;
    if (SameText(n, "intro")) return cIntro;
    if (SameText(n, "frames")) return cFrames;
    if (SameText(n, "length_ms") || SameText(n, "length ms") || SameText(n, "lengthms")) return cLengthMs;
    if (SameText(n, "loop_start") || SameText(n, "loopstart")) return cLoopStart;
    if (SameText(n, "loop_end") || SameText(n, "loopend")) return cLoopEnd;
    if (SameText(n, "priority")) return cPriority;
    if (SameText(n, "sync")) return cSync;
    return cNone;
}
// Returns the rows read; `bad` counts rows without a name.
inline std::vector<Row> ParseManifest(const std::string& text, int& bad) {
    std::vector<Row> rows;
    bad = 0;
    std::vector<Column> cols = {cId, cNone, cNone, cMode, cAudio, cVolume};
    bool header = false;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (line.size() >= 3 && static_cast<uint8_t>(line[0]) == 0xEF && static_cast<uint8_t>(line[1]) == 0xBB && static_cast<uint8_t>(line[2]) == 0xBF) line.erase(0, 3);
        const std::string trimmed = Trimmed(line);
        if (trimmed.empty()) continue;
        if (trimmed[0] == '#') {
            // "# id<TAB>label..." is the header; other comments are skipped
            if (header) continue;
            std::vector<std::string> names = SplitTabs(Trimmed(trimmed.substr(1)));
            if (names.size() < 2 || ColumnOf(names[0]) != cId) continue;
            cols.clear();
            for (const std::string& n : names) cols.push_back(ColumnOf(n));
            header = true;
            continue;
        }
        std::vector<std::string> cells = SplitTabs(line);
        if (!header && cells.size() >= 2 && ColumnOf(cells[0]) == cId) {
            cols.clear();
            for (const std::string& n : cells) cols.push_back(ColumnOf(n));
            header = true;
            continue;
        }
        Row r;
        for (size_t i = 0; i < cells.size() && i < cols.size(); ++i) {
            const std::string& v = cells[i];
            switch (cols[i]) {
            case cId: r.id = v; break;
            case cLabel: r.label = v; break;
            case cAudio:
                if (v == "-") r.noAudio = true;
                else r.audio = v;
                break;
            case cVolume: if (!v.empty()) { const int n = std::atoi(v.c_str()); r.volume = n < 0 ? 0 : n > 200 ? 200 : n; } break;
            case cMode: r.mode = ParseMode(v); break;
            case cIntro: r.intro = v; break;
            case cFrames: r.frames = static_cast<unsigned>(std::strtoul(v.c_str(), nullptr, 10)); break;
            case cLengthMs: r.lengthMs = static_cast<unsigned>(std::strtoul(v.c_str(), nullptr, 10)); break;
            case cLoopStart: if (!v.empty()) r.loopStart = std::strtoll(v.c_str(), nullptr, 10); break;
            case cLoopEnd: if (!v.empty()) r.loopEnd = std::strtoll(v.c_str(), nullptr, 10); break;
            case cPriority: r.priority = std::atoi(v.c_str()); break;
            case cSync:
                if (v.empty() || SameText(v.c_str(), "auto")) r.sync = -1;
                else if (SameText(v.c_str(), "off")) r.sync = 0;
                else { const int k = std::atoi(v.c_str()); r.sync = k > 0 && k <= 64 ? k : -1; }
                break;
            default: break;
            }
        }
        if (r.id.empty()) { ++bad; continue; }
        rows.push_back(r);
    }
    return rows;
}
// A row belongs to a state when its name is the state or the state is coop_emote_<name>.
inline bool RowMatches(const Row& r, const char* state) {
    if (!state || r.id.empty()) return false;
    if (SameText(r.id.c_str(), state)) return true;
    static const char kPrefix[] = "coop_emote_";
    const size_t n = sizeof(kPrefix) - 1;
    size_t i = 0;
    while (i < n && state[i] && Lower(state[i]) == kPrefix[i]) ++i;
    if (i != n) return false;
    if (SameText(r.id.c_str(), state + n)) return true;
    // the clip states carry _loop / _intro after the name (coop_emote_floss_loop for row floss)
    const size_t len = r.id.size();
    return std::strlen(state + n) > len && _strnicmp(state + n, r.id.c_str(), len) == 0 &&
           (SameText(state + n + len, "_loop") || SameText(state + n + len, "_intro"));
}
// Name matching for a music folder the user filled without renaming: "09 - Ride The Pony (Version A).flac"
// gives the key "ridethepony" and rank 1. Keys: lower case letters and digits, a leading "NN - " track
// number and every bracketed part dropped. Lower ranks win: plain 0, a version or other bracket 1,
// "with claps" 2, "w Intro" 3 (intro and loop in one file).
inline std::string NameKey(const char* name, int* rank = nullptr) {
    std::string s = name ? name : "";
    const size_t dot = s.find_last_of('.');
    if (dot != std::string::npos && s.size() - dot <= 5) s.erase(dot);
    size_t b = 0;
    while (b < s.size() && s[b] >= '0' && s[b] <= '9') ++b;
    if (b && b + 2 < s.size() && s[b] == ' ' && s[b + 1] == '-') s.erase(0, b + 2);
    int r = 0;
    std::string key, bracket;
    int depth = 0;
    for (char c : s) {
        if (c == '(' || c == '[') { ++depth; bracket.clear(); continue; }
        if ((c == ')' || c == ']') && depth) {
            --depth;
            std::string low;
            for (char k : bracket) low += Lower(k);
            const int here = low.find("intro") != std::string::npos ? 3 : low.find("clap") != std::string::npos ? 2 : 1;
            if (here > r) r = here;
            continue;
        }
        if (depth) { bracket += c; continue; }
        const char l = Lower(c);
        if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) key += l;
    }
    if (rank) *rank = r;
    return key;
}
// The key of a state or row name: coop_emote_ and _loop / _intro dropped.
inline std::string StateKey(const char* state) {
    std::string s = state ? state : "";
    if (s.size() > 11 && _strnicmp(s.c_str(), "coop_emote_", 11) == 0) s.erase(0, 11);
    for (const char* suffix : {"_loop", "_intro"}) {
        const size_t n = std::strlen(suffix);
        if (s.size() > n && SameText(s.c_str() + s.size() - n, suffix)) { s.erase(s.size() - n); break; }
    }
    return NameKey(s.c_str());
}
inline const Row* FindRow(const std::vector<Row>& rows, const char* state) {
    for (const Row& r : rows)
        if (RowMatches(r, state)) return &r;
    return nullptr;
}
// The clip's length in seconds: frames at 30 per second, else length_ms; 0 when unknown.
inline double ClipSeconds(const Row* r) {
    if (!r) return 0.0;
    if (r->frames > 1) return static_cast<double>(r->frames) / 30.0;
    return r->lengthMs ? r->lengthMs / 1000.0 : 0.0;
}

// --- loop sync ---
// k animation cycles per audio loop (or m audio loops per animation cycle); the dancer plays at
// `speed` so both meet. Refused beyond maxStretch (0.08 = 8 %).
struct SyncPlan { bool ok = false; int k = 0, m = 0; double speed = 1.0; const char* why = ""; };
inline SyncPlan PlanSync(double clipSec, double loopSec, double maxStretch, int fixedK = -1) {
    SyncPlan p;
    if (fixedK == 0) { p.why = "sync off for this emote"; return p; }
    if (!(clipSec > 0.05)) { p.why = "clip length unknown"; return p; }
    if (!(loopSec > 0.05)) { p.why = "audio loop too short"; return p; }
    if (fixedK > 0) {
        p.k = fixedK;
        p.m = 1;
        p.speed = fixedK * clipSec / loopSec;
    } else if (loopSec >= clipSec) {
        p.k = static_cast<int>(std::lround(loopSec / clipSec));
        if (p.k < 1) p.k = 1;
        p.m = 1;
        p.speed = p.k * clipSec / loopSec;
    } else {
        p.k = 1;
        p.m = static_cast<int>(std::lround(clipSec / loopSec));
        if (p.m < 1) p.m = 1;
        p.speed = clipSec / (p.m * loopSec);
    }
    if (std::fabs(p.speed - 1.0) > maxStretch + 1e-9) {
        p.why = "stretch beyond the limit";
        return p;
    }
    p.ok = true;
    p.why = "synced";
    return p;
}
// Where in the buffer the n-th played frame lies, with the intro [0, loopStart) once and the
// loop repeating; -1 past the end of a sound that does not loop.
inline int64_t BufferFrame(uint64_t played, size_t total, size_t loopStart, size_t loopLength, bool looping) {
    if (!total) return -1;
    if (!looping) return played < total ? static_cast<int64_t>(played) : -1;
    if (!loopLength || loopStart + loopLength > total) { loopStart = 0; loopLength = total; }
    const uint64_t loopEnd = loopStart + loopLength;
    if (played < loopEnd) return static_cast<int64_t>(played);
    return static_cast<int64_t>(loopStart + (played - loopStart) % loopLength);
}
// The audio's own clock is nudged toward the animation's: at most maxNudge (0.005 = 0.5 %, not
// audible), so that `errorSec` (audio ahead > 0) would be gone after about horizonSec.
inline float DriftRatio(double errorSec, double maxNudge, double horizonSec) {
    double r = horizonSec > 0.0 ? -errorSec / horizonSec : 0.0;
    if (r > maxNudge) r = maxNudge;
    if (r < -maxNudge) r = -maxNudge;
    return static_cast<float>(1.0 + r);
}
inline bool NeedsResync(double errorSec, double limitSec) { return std::fabs(errorSec) > limitSec; }

// --- who is heard how loud ---
enum Class : uint8_t { kBot = 1, kHuman = 2, kLocal = 3 };
enum Why : uint8_t { kFull, kDuckedSelf, kDuckedOther, kMutedCount, kDuplicate, kWhyCount };
inline const char* WhyName(Why w) {
    static const char* const kNames[] = {"full", "ducked (you dance)", "ducked (another is nearer)", "muted (over the track count)", "muted (same track already plays)"};
    return w < kWhyCount ? kNames[w] : "?";
}
struct MixConfig {
    float duckSelf = 0.3f;    // everyone else while you dance
    float duckOthers = 0.35f; // the others behind the first one
    int maxTracks = 3;        // heard at once, yours included
    float stickMeters = 2.0f; // the first one keeps its place unless another is this much nearer
};
struct MixTrack {
    // in
    uint64_t key = 0;
    uint32_t audioId = 0;
    Class cls = kBot;
    int priority = 0;
    float distance = 0.0f;
    uint32_t startedAt = 0;
    bool leaderBefore = false, firstBefore = false;
    // out
    float gain = 0.0f;
    Why why = kFull;
    bool leader = false, first = false;
};
// One copy per audio id plays (the best ranked, the one already playing on a tie); then
// yours, then humans before bots, a higher priority, the nearest.
inline bool Before(const MixTrack& a, const MixTrack& b, float stick) {
    if (a.cls != b.cls) return a.cls > b.cls;
    if (a.priority != b.priority) return a.priority > b.priority;
    const float da = a.distance - (a.firstBefore ? stick : 0.0f), db = b.distance - (b.firstBefore ? stick : 0.0f);
    if (da != db) return da < db;
    return a.startedAt < b.startedAt;
}
inline void Mix(MixTrack* t, int count, const MixConfig& c) {
    for (int i = 0; i < count; ++i) { t[i].leader = false; t[i].first = false; t[i].gain = 0.0f; t[i].why = kDuplicate; }
    for (int i = 0; i < count; ++i) {
        if (t[i].leader) continue;
        int best = -1;
        for (int j = 0; j < count; ++j) {
            if (t[j].audioId != t[i].audioId) continue;
            if (best < 0) { best = j; continue; }
            const MixTrack& a = t[j];
            const MixTrack& b = t[best];
            // the copy already heard stays unless a higher class arrives
            if (a.cls != b.cls) { if (a.cls > b.cls) best = j; continue; }
            if (a.leaderBefore != b.leaderBefore) { if (a.leaderBefore) best = j; continue; }
            if (a.startedAt != b.startedAt) { if (a.startedAt < b.startedAt) best = j; continue; }
            if (a.distance < b.distance) best = j;
        }
        if (best >= 0) t[best].leader = true;
    }
    int order[32], n = 0;
    for (int i = 0; i < count && n < 32; ++i)
        if (t[i].leader) order[n++] = i;
    for (int i = 1; i < n; ++i)
        for (int j = i; j > 0 && Before(t[order[j]], t[order[j - 1]], c.stickMeters); --j) {
            const int s = order[j];
            order[j] = order[j - 1];
            order[j - 1] = s;
        }
    const bool self = n > 0 && t[order[0]].cls == kLocal;
    int others = 0;
    for (int r = 0; r < n; ++r) {
        MixTrack& m = t[order[r]];
        if (r >= (c.maxTracks > 0 ? c.maxTracks : 1)) { m.why = kMutedCount; m.gain = 0.0f; continue; }
        if (m.cls == kLocal && r == 0) { m.why = kFull; m.gain = 1.0f; m.first = true; continue; }
        const float top = self ? c.duckSelf : 1.0f;
        if (others == 0) {
            m.gain = top;
            m.why = self ? kDuckedSelf : kFull;
            m.first = !self;
        } else {
            m.gain = top * c.duckOthers;
            m.why = kDuckedOther;
        }
        ++others;
    }
}
// Toward a target in dtMs, a full swing taking fadeMs: no clicks when a track starts, stops or ducks.
inline float Fade(float now, float target, unsigned dtMs, unsigned fadeMs) {
    const float step = fadeMs ? static_cast<float>(dtMs) / static_cast<float>(fadeMs) : 1.0f;
    if (now < target) return now + step < target ? now + step : target;
    return now - step > target ? now - step : target;
}

// --- placement ---
// XAudio2 matrix (destination rows, source columns) for a source of `in` channels: `pan` is the
// mono panning from X3DAudio per output channel; `width` 0..1 keeps that much of the plain stereo
// picture (close by), the rest comes from the dancer's direction.
inline void StereoMatrix(const float* pan, unsigned outCh, unsigned in, float width, float* out) {
    if (width < 0.0f) width = 0.0f;
    if (width > 1.0f) width = 1.0f;
    for (unsigned c = 0; c < outCh; ++c)
        for (unsigned i = 0; i < in; ++i) {
            const float direct = in == 1 ? (c < 2 ? 0.707f : 0.0f) : (c == i ? 1.0f : 0.0f);
            const float placed = pan[c] * (in == 1 ? 1.0f : 0.5f);
            out[c * in + i] = width * direct + (1.0f - width) * placed;
        }
}
// Close to the dancer the music keeps its stereo picture, from twice the near distance on it comes from his place.
inline float WidthFor(float distance, float nearM) {
    if (nearM <= 0.0f || distance <= nearM) return 0.6f;
    if (distance >= nearM * 2.0f) return 0.0f;
    return 0.6f * (nearM * 2.0f - distance) / nearM;
}

}  // namespace coop_emote_audio
