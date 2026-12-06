// Dead Space 2 United by Richard Hafer.
// Emote music: audio id, WAV path, loop tags, manifest, loop sync and drift, the mix and the packet fields.
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include "../src/coop_emote_audio.h"
#include "../src/coop_emotes.h"

using namespace coop_emote_audio;

namespace {
int failures = 0, checks = 0;
void Check(bool ok, const char* what, int line) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL line %d: %s\n", line, what); }
}
#define CHECK(x) Check((x), #x, __LINE__)
bool Near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps; }

void Put16(std::vector<uint8_t>& v, unsigned x) { v.push_back(static_cast<uint8_t>(x)); v.push_back(static_cast<uint8_t>(x >> 8)); }
void Put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (i * 8))); }
void PutText(std::vector<uint8_t>& v, const char* s) { while (*s) v.push_back(static_cast<uint8_t>(*s++)); }
std::vector<uint8_t> Wav(unsigned format, unsigned channels, unsigned rate, unsigned bits, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> v;
    PutText(v, "RIFF");
    Put32(v, static_cast<uint32_t>(36 + data.size()));
    PutText(v, "WAVEfmt ");
    Put32(v, 16);
    Put16(v, format);
    Put16(v, channels);
    Put32(v, rate);
    Put32(v, rate * channels * bits / 8);
    Put16(v, channels * bits / 8);
    Put16(v, bits);
    PutText(v, "data");
    Put32(v, static_cast<uint32_t>(data.size()));
    v.insert(v.end(), data.begin(), data.end());
    return v;
}

void Ids() {
    CHECK(AudioId("Song.OGG", 1000) == AudioId("song.ogg", 1000));
    CHECK(AudioId("song.ogg", 1000) != AudioId("song.ogg", 1001));
    CHECK(AudioId("song.ogg", 1000) != AudioId("song2.ogg", 1000));
    CHECK(AudioId("", 0) != 0);
}

void Wavs() {
    Pcm p;
    std::string error;
    std::vector<uint8_t> d;
    Put16(d, 1000); Put16(d, static_cast<unsigned>(-1000 & 0xFFFF)); Put16(d, 2000); Put16(d, 0);
    CHECK(DecodeWav(Wav(1, 2, 44100, 16, d).data(), Wav(1, 2, 44100, 16, d).size(), p, error));
    CHECK(p.channels == 2 && p.rate == 44100 && p.Frames() == 2);
    CHECK(p.samples[0] == 1000 && p.samples[1] == -1000 && p.samples[2] == 2000);
    // 8 bit mono: 128 is silence
    std::vector<uint8_t> e = {128, 255, 0};
    std::vector<uint8_t> w = Wav(1, 1, 22050, 8, e);
    CHECK(DecodeWav(w.data(), w.size(), p, error) && p.channels == 1 && p.Frames() == 3);
    CHECK(p.samples[0] == 0 && p.samples[1] > 32000 && p.samples[2] == -32768);
    // 24 bit
    std::vector<uint8_t> f = {0x00, 0x00, 0x40, 0x00, 0x00, 0xC0};
    w = Wav(1, 1, 48000, 24, f);
    CHECK(DecodeWav(w.data(), w.size(), p, error) && p.samples[0] == 16384 && p.samples[1] == -16384);
    // float
    std::vector<uint8_t> g;
    const float half = 0.5f;
    uint32_t bitsHalf;
    std::memcpy(&bitsHalf, &half, 4);
    Put32(g, bitsHalf);
    w = Wav(3, 1, 48000, 32, g);
    CHECK(DecodeWav(w.data(), w.size(), p, error) && std::abs(p.samples[0] - 16384) <= 1);
    // four channels fold into stereo without clipping
    std::vector<uint8_t> h;
    for (int c = 0; c < 4; ++c) Put16(h, 20000);
    w = Wav(1, 4, 48000, 16, h);
    CHECK(DecodeWav(w.data(), w.size(), p, error) && p.channels == 2 && p.samples[0] == 20000 && p.samples[1] == 20000);
    // refused
    w = Wav(2, 1, 48000, 4, e);   // ADPCM
    CHECK(!DecodeWav(w.data(), w.size(), p, error));
    const uint8_t junk[16] = {'R', 'I', 'F', 'X'};
    CHECK(!DecodeWav(junk, sizeof(junk), p, error));
    // an intro in front of the loop
    Pcm intro, loop;
    intro.rate = loop.rate = 48000;
    intro.channels = loop.channels = 2;
    intro.samples.assign(10, 1);
    loop.samples.assign(20, 2);
    size_t seam = 0;
    CHECK(Join(intro, loop, seam) && seam == 5 && loop.Frames() == 15 && loop.samples[0] == 1 && loop.samples[10] == 2);
    Pcm other = intro;
    other.rate = 44100;
    Pcm loop2 = loop;
    CHECK(!Join(other, loop2, seam));
}

std::vector<uint8_t> Comments(const std::vector<std::string>& c) {
    std::vector<uint8_t> v;
    PutText(v, "OggS...junk");
    v.push_back(3);
    PutText(v, "vorbis");
    Put32(v, 5);
    PutText(v, "Lavf5");
    Put32(v, static_cast<uint32_t>(c.size()));
    for (const std::string& s : c) { Put32(v, static_cast<uint32_t>(s.size())); PutText(v, s.c_str()); }
    PutText(v, "\x05vorbis-setup");
    return v;
}
void Tags() {
    std::vector<uint8_t> v = Comments({"TITLE=x", "LOOPSTART=44100", "LOOPLENGTH=88200"});
    LoopTags t = FindLoopTags(v.data(), v.size());
    CHECK(t.found && t.start == 44100 && t.length == 88200);
    v = Comments({"loopstart=100", "LOOPEND=600"});
    t = FindLoopTags(v.data(), v.size());
    CHECK(t.found && t.start == 100 && t.length == 500);
    // the next comment's length byte is '1' (49): not read as a digit
    v = Comments({"LOOPSTART=7", std::string(49, 'a')});
    t = FindLoopTags(v.data(), v.size());
    CHECK(t.found && t.start == 7 && t.length == 0);
    v = Comments({"TITLE=y"});
    CHECK(!FindLoopTags(v.data(), v.size()).found);
    // loop region: manifest columns, then tags, then the intro seam, else the whole file
    LoopTags tags;
    tags.found = true;
    tags.start = 1000;
    tags.length = 5000;
    Region r = LoopRegion(10000, -1, -1, tags, 0);
    CHECK(r.start == 1000 && r.length == 5000 && std::strcmp(r.from, "loop tags") == 0);
    r = LoopRegion(10000, 2000, 4000, tags, 0);
    CHECK(r.start == 2000 && r.length == 2000);
    r = LoopRegion(10000, -1, -1, LoopTags{}, 3000);
    CHECK(r.start == 3000 && r.length == 7000);
    r = LoopRegion(10000, -1, -1, tags, 500);   // tags count in the loop file, behind the joined intro
    CHECK(r.start == 1500 && r.length == 5000);
    tags.start = 20000;   // past the end: ignored
    r = LoopRegion(10000, -1, -1, tags, 0);
    CHECK(r.start == 0 && r.length == 10000);
}

void Manifest() {
    int bad = 0;
    const std::string text =
        "\xEF\xBB\xBF# id\tlabel\tcategory\tloop\tintro\toutro\ttrim_end\tfix\taudio\tvolume\tsync\tframes\r\n"
        "# a comment\n"
        "boogie_loop\tBoogie\tdance\tloop\tboogie_intro\t\t0\t\tboogie.ogg\t80\tauto\t120\n"
        "wave\tWave\tgesture\tonce\t\t\t\t\t-\t250\toff\t45\n"
        "\tno name\n"
        "boogie_intro\tBoogie in\tdance\tonce\t\t\t\t\t\t100\t\t30\n";
    std::vector<Row> rows = ParseManifest(text, bad);
    CHECK(rows.size() == 3 && bad == 1);
    CHECK(rows[0].id == "boogie_loop" && rows[0].audio == "boogie.ogg" && rows[0].volume == 80 && rows[0].mode == kLoop && rows[0].intro == "boogie_intro");
    CHECK(rows[0].frames == 120 && Near(ClipSeconds(&rows[0]), 4.0) && rows[0].sync == -1);
    CHECK(rows[1].noAudio && rows[1].volume == 200 && rows[1].mode == kOnce && rows[1].sync == 0);
    CHECK(FindRow(rows, "coop_emote_boogie_loop") == &rows[0]);
    CHECK(FindRow(rows, "BOOGIE_LOOP") == &rows[0]);
    CHECK(FindRow(rows, "coop_emote_nothing") == nullptr);
    CHECK(FindRow(rows, "coop_emote_") == nullptr);
    // the user's short layout without a header: name, label, category, mode, audio, volume
    rows = ParseManifest("salute\tSalute\tgesture\tintro+loop\tsalute.mp3\t60\n", bad);
    CHECK(rows.size() == 1 && rows[0].mode == kIntroLoop && rows[0].audio == "salute.mp3" && rows[0].volume == 60);
    // a header line without '#', with other names
    rows = ParseManifest("name\tlabel\tcategory\tmode\taudio file\tvolume\tlength_ms\nx\tX\tdance\tloop\tx.wav\t100\t2500\n", bad);
    CHECK(rows.size() == 1 && rows[0].audio == "x.wav" && Near(ClipSeconds(&rows[0]), 2.5));
    CHECK(ClipSeconds(nullptr) == 0.0);
}

void Sync() {
    SyncPlan p = PlanSync(2.0, 8.0, 0.08);
    CHECK(p.ok && p.k == 4 && Near(p.speed, 1.0));
    p = PlanSync(2.0, 8.4, 0.08);
    CHECK(p.ok && p.k == 4 && Near(p.speed, 8.0 / 8.4));
    p = PlanSync(3.0, 10.0, 0.08);   // k 3 needs 0.9
    CHECK(!p.ok && Near(p.speed, 0.9));
    p = PlanSync(4.0, 1.02, 0.08);   // four audio loops per cycle
    CHECK(p.ok && p.m == 4 && Near(p.speed, 4.0 / 4.08));
    p = PlanSync(2.0, 7.0, 0.08, 4);   // fixed k from the manifest
    CHECK(!p.ok && p.k == 4);
    p = PlanSync(2.0, 8.0, 0.08, 0);
    CHECK(!p.ok);
    CHECK(!PlanSync(0.0, 8.0, 0.08).ok);
    CHECK(PlanSync(2.0, 2.15, 0.08).ok && !PlanSync(2.0, 2.2, 0.08).ok);
    // intro [0,100) then the loop [100,400)
    CHECK(BufferFrame(50, 400, 100, 300, true) == 50);
    CHECK(BufferFrame(399, 400, 100, 300, true) == 399);
    CHECK(BufferFrame(400, 400, 100, 300, true) == 100);
    CHECK(BufferFrame(1000, 400, 100, 300, true) == 100 + (900 % 300));
    CHECK(BufferFrame(399, 400, 0, 0, false) == 399 && BufferFrame(400, 400, 0, 0, false) == -1);
    CHECK(BufferFrame(450, 400, 0, 0, true) == 50);   // no region: the whole file
    // drift: the audio ahead slows down a little, never more than the limit
    CHECK(DriftRatio(0.01, 0.005, 2.0) < 1.0f && DriftRatio(0.01, 0.005, 2.0) > 0.994f);
    CHECK(Near(DriftRatio(1.0, 0.005, 2.0), 0.995) && Near(DriftRatio(-1.0, 0.005, 2.0), 1.005));
    CHECK(DriftRatio(0.0, 0.005, 2.0) == 1.0f);
    CHECK(NeedsResync(0.3, 0.25) && NeedsResync(-0.3, 0.25) && !NeedsResync(0.2, 0.25));
}

MixTrack T(uint64_t key, uint32_t id, Class cls, float distance, uint32_t at = 0) {
    MixTrack t;
    t.key = key;
    t.audioId = id;
    t.cls = cls;
    t.distance = distance;
    t.startedAt = at;
    return t;
}
void Mixing() {
    MixConfig c;
    c.duckSelf = 0.3f;
    c.duckOthers = 0.5f;
    c.maxTracks = 3;
    // you dance: you full, the nearest partner ducked, the next further, the rest muted
    MixTrack t[5] = {T(1, 10, kHuman, 5.0f), T(2, 11, kLocal, 0.0f), T(3, 12, kHuman, 2.0f), T(4, 13, kBot, 1.0f), T(5, 14, kHuman, 9.0f)};
    Mix(t, 5, c);
    CHECK(t[1].gain == 1.0f && t[1].why == kFull);
    CHECK(Near(t[2].gain, 0.3) && t[2].why == kDuckedSelf);
    CHECK(Near(t[0].gain, 0.15) && t[0].why == kDuckedOther);
    CHECK(t[4].gain == 0.0f && t[4].why == kMutedCount);
    CHECK(t[3].gain == 0.0f && t[3].why == kMutedCount);   // bots rank below humans, even nearer
    // nobody local: the nearest human plays full
    MixTrack u[3] = {T(1, 10, kHuman, 5.0f), T(3, 12, kHuman, 2.0f), T(4, 13, kBot, 1.0f)};
    Mix(u, 3, c);
    CHECK(u[1].gain == 1.0f && u[1].first && Near(u[0].gain, 0.5) && Near(u[2].gain, 0.5));
    // the same file from you and two bots joining at once: one copy
    MixTrack v[3] = {T(1, 10, kLocal, 0.0f, 100), T(2, 10, kBot, 1.0f, 100), T(3, 10, kBot, 2.0f, 100)};
    Mix(v, 3, c);
    CHECK(v[0].gain == 1.0f && v[1].why == kDuplicate && v[2].why == kDuplicate && v[1].gain == 0.0f);
    // two partners with the same file: the copy already heard stays, even when the other is nearer
    MixTrack w[2] = {T(1, 20, kHuman, 8.0f, 100), T(2, 20, kHuman, 1.0f, 50)};
    w[0].leaderBefore = true;
    Mix(w, 2, c);
    CHECK(w[0].leader && w[0].gain == 1.0f && w[1].why == kDuplicate);
    // the first keeps its place unless another is clearly nearer
    MixTrack x[2] = {T(1, 30, kHuman, 4.0f), T(2, 31, kHuman, 3.0f)};
    x[0].firstBefore = true;
    Mix(x, 2, c);
    CHECK(x[0].gain == 1.0f && Near(x[1].gain, 0.5));
    x[1].distance = 1.5f;
    Mix(x, 2, c);
    CHECK(x[1].gain == 1.0f);
    // a higher priority beats distance within a class
    MixTrack y[2] = {T(1, 40, kHuman, 1.0f), T(2, 41, kHuman, 20.0f)};
    y[1].priority = 1;
    Mix(y, 2, c);
    CHECK(y[1].gain == 1.0f && Near(y[0].gain, 0.5));
    // one track at most: while you dance the others are muted
    c.maxTracks = 1;
    MixTrack z[2] = {T(1, 50, kLocal, 0.0f), T(2, 51, kHuman, 1.0f)};
    Mix(z, 2, c);
    CHECK(z[0].gain == 1.0f && z[1].gain == 0.0f && z[1].why == kMutedCount);
    Mix(z, 0, c);
    // fades
    CHECK(Near(Fade(0.0f, 1.0f, 15, 150), 0.1));
    CHECK(Fade(0.95f, 1.0f, 15, 150) == 1.0f && Fade(0.05f, 0.0f, 15, 150) == 0.0f);
    CHECK(Near(Fade(1.0f, 0.3f, 50, 250), 0.8));
    CHECK(Fade(0.2f, 0.7f, 10, 0) == 0.7f);
    CHECK(std::strcmp(WhyName(kDuplicate), "muted (same track already plays)") == 0);
}

void Matrix() {
    float pan[2] = {1.0f, 0.0f}, m[4];
    StereoMatrix(pan, 2, 2, 1.0f, m);   // close: plain stereo
    CHECK(m[0] == 1.0f && m[1] == 0.0f && m[2] == 0.0f && m[3] == 1.0f);
    StereoMatrix(pan, 2, 2, 0.0f, m);   // far: both channels from the left
    CHECK(Near(m[0], 0.5) && Near(m[1], 0.5) && m[2] == 0.0f && m[3] == 0.0f);
    float mono[2];
    StereoMatrix(pan, 2, 1, 1.0f, mono);
    CHECK(Near(mono[0], 0.707) && Near(mono[1], 0.707));
    CHECK(WidthFor(1.0f, 3.0f) == 0.6f && WidthFor(6.0f, 3.0f) == 0.0f && Near(WidthFor(4.5f, 3.0f), 0.3));
}

void Wire() {
    // the audio fields took the old six spare bytes: same size, same place
    CHECK(sizeof(coop_emotes::Packet) == 34);
    CHECK(offsetof(coop_emotes::Packet, audioId) == 28 && offsetof(coop_emotes::Packet, audioSpeed) == 32);
    coop_emotes::Packet p{};
    p.magic = coop_emotes::kMagic;
    p.version = coop_emotes::kVersion;
    p.kind = coop_emotes::kStart;
    p.token = 5;
    p.audioId = 0xDEADBEEF;
    CHECK(coop_emotes::Valid(p));
}
}  // namespace

int main() {
    Ids();
    Wavs();
    Tags();
    Manifest();
    Sync();
    Mixing();
    Matrix();
    Wire();
    std::printf("coop_emote_audio_tests: %d checks, %d failed\n", checks, failures);
    std::printf(failures ? "FAILED\n" : "PASS\n");
    return failures ? 1 : 0;
}
