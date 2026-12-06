// Dead Space 2 United by Richard Hafer.
// Emote music ([Emotes] Audio, coop_emote_audio.h). The user's own files in
// plugins\DS2United_emotes\audio (wav, ogg, mp3; nothing ships with the mod) play through the
// voices' XAudio2 device (voices::EnsureDevice), so they follow the focus fade and stop with the
// engine in the pause. Which file: the audio column of plugins\DS2United_emotes\emotes.tsv, else
// <state>.ogg/.mp3/.wav (or the name after coop_emote_).
//  * Own emote: 2D stereo. Partners' and bots' emotes: at the dancer, panned from the camera,
//    quieter with distance and muffled behind walls (as the voices).
//  * Mix (coop_emote_audio::Mix): one copy per file, yours first, humans before bots, the
//    nearest; while you dance the rest is ducked, beyond AudioMaxTracks muted. Every change fades.
//  * Loop sync: a loop emote with a known clip length (frames or length_ms in the manifest) plays
//    at Animated::SetAnimSpeed (0x00751F40, thiscall(float), as the scene partner calls it) when
//    k clip cycles fit one audio loop within MaxStretchPercent. The audio follows the
//    animation's clock (game time x speed): nudged by at most 0.5 %, restarted at the right
//    spot when it is more than 250 ms off.
//  * Partners: the EMOT packet carries the file's id (name and size); a partner without the
//    same file stays silent and says so in the log.
namespace emote_audio {
namespace ea = coop_emote_audio;
bool enabled = true, ready = false, syncOn = true;
float volume = 1.0f, nearM = 3.0f, farM = 40.0f, maxStretch = 0.08f;
unsigned fadeMs = 150, duckFadeMs = 250;
size_t cacheBytes = 96u << 20;
ea::MixConfig mix;
std::string folder, audioFolder, musicFolder, manifestPath;
std::vector<ea::Row> rows;
std::vector<uint32_t> rowIds;   // per row: sdbm(id) and sdbm(coop_emote_<id>)
bool manifestFound = false;

volatile LONG lines = 0, starts = 0, noFile = 0, partnerSilent = 0, partnerMissing = 0, partnerMismatch = 0, decodesOk = 0, decodesFailed = 0, plays = 0,
              tooLate = 0, voiceFailures = 0, submitFallbacks = 0, synced = 0, notSynced = 0, speedsSet = 0, speedsFailed = 0, corrections = 0, resyncs = 0,
              duckChanges = 0, duplicates = 0, stops = 0, ringOuts = 0, ringCuts = 0, cacheDrops = 0, dropped = 0, faults = 0;
constexpr double kRingOutMaxSeconds = 1.5;   // the longest tail a finished one-shot rings out
void Line(const char* format, ...) {
    if (InterlockedIncrement(&lines) > 300) return;
    char buffer[480];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    gate::Event("emote audio: %s", buffer);
}

// --- the files ---
struct File { std::string name, dir; uint64_t size = 0; uint32_t id = 0; bool music = false; };
std::vector<File> files;
// [Emotes] MusicFolder: files found by their names, the best rank per key (see ea::NameKey)
std::map<std::string, size_t> musicByKey;
std::map<std::string, int> musicRank;
DWORD scannedAt = 0;
bool AudioName(const char* name) {
    const char* dot = std::strrchr(name, '.');
    return dot && (ea::SameText(dot, ".ogg") || ea::SameText(dot, ".oga") || ea::SameText(dot, ".mp3") || ea::SameText(dot, ".wav") || ea::SameText(dot, ".flac"));
}
void ScanDir(const std::string& dir, bool music) {
    if (dir.empty()) return;
    WIN32_FIND_DATAA f{};
    const HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !AudioName(f.cFileName)) continue;
        File one;
        one.name = f.cFileName;
        one.dir = dir;
        one.music = music;
        one.size = (static_cast<uint64_t>(f.nFileSizeHigh) << 32) | f.nFileSizeLow;
        one.id = ea::AudioId(f.cFileName, one.size);
        files.push_back(one);
        if (music) {
            int rank = 0;
            const std::string key = ea::NameKey(f.cFileName, &rank);
            const auto it = musicRank.find(key);
            if (!key.empty() && (it == musicRank.end() || rank < it->second)) { musicRank[key] = rank; musicByKey[key] = files.size() - 1; }
        }
    } while (FindNextFileA(h, &f) && files.size() < 8192);
    FindClose(h);
}
void Scan() {
    files.clear();
    musicByKey.clear();
    musicRank.clear();
    ScanDir(audioFolder, false);
    ScanDir(musicFolder, true);
}
const File* ByKey(const std::string& key) {
    const auto it = key.empty() ? musicByKey.end() : musicByKey.find(key);
    return it == musicByKey.end() ? nullptr : &files[it->second];
}
const File* FileNamed(const std::string& name) {
    for (const File& f : files)
        if (ea::SameText(f.name.c_str(), name.c_str())) return &f;
    return nullptr;
}
const File* FileWithId(uint32_t id) {
    for (const File& f : files)
        if (f.id == id) return &f;
    return nullptr;
}
const File* ByStem(const std::string& stem) {
    static const char* const kExt[] = {".ogg", ".mp3", ".wav", ".oga"};
    for (const char* e : kExt)
        if (const File* f = FileNamed(stem + e)) return f;
    return nullptr;
}
const ea::Row* RowById(uint32_t id) {
    for (size_t i = 0; i < rows.size(); ++i)
        if (rowIds[i * 2] == id || rowIds[i * 2 + 1] == id) return &rows[i];
    return nullptr;
}
// The file for a state; `tried` says where it looked when there is none.
const File* Resolve(const char* state, const ea::Row* row, char* tried, size_t size) {
    if (tried && size) tried[0] = 0;
    if (row && row->noAudio) { if (tried) std::snprintf(tried, size, "the manifest says '-'"); return nullptr; }
    if (row && !row->audio.empty()) {
        const File* f = FileNamed(row->audio);
        if (!f && !std::strchr(row->audio.c_str(), '.')) f = ByStem(row->audio);
        if (!f && tried) std::snprintf(tried, size, "manifest file %s", row->audio.c_str());
        return f;
    }
    std::string stems[3];
    int n = 0;
    if (state && *state) {
        stems[n++] = state;
        if (_strnicmp(state, "coop_emote_", 11) == 0 && state[11]) stems[n++] = state + 11;
    }
    if (row && !row->id.empty()) stems[n++] = row->id;
    for (int i = 0; i < n; ++i)
        if (const File* f = ByStem(stems[i])) return f;
    // the music folder by name: the row's label ("Ride the Pony"), then the state's name
    if (row && !row->label.empty())
        if (const File* f = ByKey(ea::NameKey(row->label.c_str()))) return f;
    if (const File* f = ByKey(ea::StateKey(state && *state ? state : row ? row->id.c_str() : ""))) return f;
    if (tried) std::snprintf(tried, size, "%s.ogg/.mp3/.wav%s%s%s", n ? stems[0].c_str() : "?", n > 1 ? " and " : "", n > 1 ? stems[1].c_str() : "",
                             n > 1 ? ".*" : "");
    return nullptr;
}

// --- decoded clips, off the game thread ---
struct Clip {
    std::string key, path, introPath, name;
    ea::Pcm pcm;
    size_t seam = 0;
    ea::LoopTags tags;
    const char* decoder = "";
    DWORD decodeMs = 0;
    std::string error, introNote;
    volatile LONG state = 0;   // 0 waiting, 1 ready, 2 failed
    DWORD usedAt = 0;
    size_t Bytes() const { return pcm.samples.size() * sizeof(int16_t); }
};
SRWLOCK loadLock = SRWLOCK_INIT;
std::map<std::string, std::shared_ptr<Clip>> cache;
std::vector<std::shared_ptr<Clip>> todo;
HANDLE wake = nullptr;
bool ReadAll(const std::string& path, std::vector<uint8_t>& bytes) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    uint8_t chunk[65536];
    size_t got = 0;
    while (bytes.size() < (96u << 20) && (got = std::fread(chunk, 1, sizeof(chunk), f)) > 0) bytes.insert(bytes.end(), chunk, chunk + got);
    std::fclose(f);
    return !bytes.empty();
}
bool Decode(const std::vector<uint8_t>& b, const std::string& path, ea::Pcm& pcm, const char*& decoder, std::string& error) {
    const size_t n = b.size();
    const char* dot = std::strrchr(path.c_str(), '.');
    if (n >= 4 && std::memcmp(b.data(), "OggS", 4) == 0) { decoder = "stb_vorbis"; return emote_decode::Vorbis(b.data(), n, pcm, error); }
    if (n >= 12 && std::memcmp(b.data(), "RIFF", 4) == 0) { decoder = "wav"; return ea::DecodeWav(b.data(), n, pcm, error); }
    if ((n >= 3 && std::memcmp(b.data(), "ID3", 3) == 0) || (n >= 2 && b[0] == 0xFF && (b[1] & 0xE0) == 0xE0) || (dot && ea::SameText(dot, ".mp3"))) {
        decoder = "dr_mp3";
        return emote_decode::Mp3(b.data(), n, pcm, error);
    }
    if (n >= 4 && std::memcmp(b.data(), "fLaC", 4) == 0) { decoder = "dr_flac"; return emote_decode::Flac(b.data(), n, pcm, error); }
    decoder = "none";
    error = "not OGG, MP3, FLAC or WAV";
    return false;
}
DWORD WINAPI LoadThread(void*) {
    for (;;) {
        WaitForSingleObject(wake, INFINITE);
        for (;;) {
            std::shared_ptr<Clip> job;
            AcquireSRWLockExclusive(&loadLock);
            if (!todo.empty()) { job = todo.front(); todo.erase(todo.begin()); }
            ReleaseSRWLockExclusive(&loadLock);
            if (!job) break;
            const DWORD t0 = GetTickCount();
            std::vector<uint8_t> bytes;
            bool ok = false;
            if (!ReadAll(job->path, bytes)) job->error = "file missing or empty";
            else ok = Decode(bytes, job->path, job->pcm, job->decoder, job->error);
            if (ok && std::memcmp(bytes.data(), "OggS", 4) == 0) job->tags = ea::FindLoopTags(bytes.data(), bytes.size());
            if (ok && job->pcm.Seconds() > 900.0) { ok = false; job->error = "longer than 15 minutes"; job->pcm = ea::Pcm{}; }
            if (ok && !job->introPath.empty()) {
                std::vector<uint8_t> ib;
                ea::Pcm intro;
                const char* idec = "";
                std::string ierr;
                if (!ReadAll(job->introPath, ib) || !Decode(ib, job->introPath, intro, idec, ierr)) job->introNote = "intro not decoded (" + (ierr.empty() ? std::string("missing") : ierr) + "), loop only";
                else if (!ea::Join(intro, job->pcm, job->seam)) job->introNote = "intro has another rate or channel count, loop only";
                else job->introNote = "intro joined";
            }
            job->decodeMs = GetTickCount() - t0;
            InterlockedIncrement(ok ? &decodesOk : &decodesFailed);
            InterlockedExchange(&job->state, ok ? 1 : 2);
        }
    }
}
std::shared_ptr<Clip> Find(const std::string& key) {
    AcquireSRWLockShared(&loadLock);
    auto it = cache.find(key);
    std::shared_ptr<Clip> c = it != cache.end() ? it->second : nullptr;
    ReleaseSRWLockShared(&loadLock);
    return c;
}
std::shared_ptr<Clip> Request(const std::string& path, const std::string& introPath, const std::string& name, DWORD now) {
    const std::string key = path + "|" + introPath;
    AcquireSRWLockExclusive(&loadLock);
    auto it = cache.find(key);
    std::shared_ptr<Clip> clip;
    if (it != cache.end()) {
        clip = it->second;
    } else {
        // over the budget: drop what nobody plays, oldest first
        size_t total = 0;
        for (const auto& kv : cache) total += kv.second->Bytes();
        while (total > cacheBytes) {
            auto oldest = cache.end();
            for (auto c = cache.begin(); c != cache.end(); ++c)
                if (c->second.use_count() == 1 && c->second->state != 0 && (oldest == cache.end() || c->second->usedAt < oldest->second->usedAt)) oldest = c;
            if (oldest == cache.end()) break;
            total -= oldest->second->Bytes();
            cache.erase(oldest);
            InterlockedIncrement(&cacheDrops);
        }
        clip = std::make_shared<Clip>();
        clip->key = key;
        clip->path = path;
        clip->introPath = introPath;
        clip->name = name;
        cache[key] = clip;
        todo.push_back(clip);
    }
    clip->usedAt = now;
    ReleaseSRWLockExclusive(&loadLock);
    if (clip->state == 0) SetEvent(wake);
    return clip;
}
size_t CacheBytes() {
    size_t total = 0;
    AcquireSRWLockShared(&loadLock);
    for (const auto& kv : cache) total += kv.second->Bytes();
    ReleaseSRWLockShared(&loadLock);
    return total;
}

// What a state would play: the file, the intro file and the row.
struct Pick { const File* file = nullptr; const ea::Row* row = nullptr; std::string path, introPath; char tried[160] = ""; };
Pick PickFor(const char* state, uint32_t stateId) {
    Pick p;
    p.row = state && *state ? ea::FindRow(rows, state) : RowById(stateId);
    p.file = Resolve(state, p.row, p.tried, sizeof(p.tried));
    if (!p.file) return p;
    p.path = p.file->dir + "\\" + p.file->name;
    if (p.row && !p.row->intro.empty()) {
        const ea::Row* introRow = ea::FindRow(rows, p.row->intro.c_str());
        if (const File* f = Resolve(p.row->intro.c_str(), introRow, nullptr, 0)) p.introPath = f->dir + "\\" + f->name;
    }
    return p;
}
bool Loops(const ea::Row* row, bool loop) { return row && row->mode != ea::kModeUnknown ? row->mode != ea::kOnce : loop; }
ea::Region RegionOf(const Clip& c, const ea::Row* row) {
    return ea::LoopRegion(c.pcm.Frames(), row ? row->loopStart : -1, row ? row->loopEnd : -1, c.tags, c.seam);
}
ea::SyncPlan PlanOf(const Clip& c, const ea::Row* row, bool loop, const ea::Region& region) {
    ea::SyncPlan p;
    if (!loop) { p.why = "one-shot"; return p; }
    if (!syncOn) { p.why = "SyncAudio=0"; return p; }
    return ea::PlanSync(ea::ClipSeconds(row), static_cast<double>(region.length) / c.pcm.rate, maxStretch, row ? row->sync : -1);
}

// --- the dancer's animation clock ---
__declspec(noinline) bool SetSpeed(uint32_t entity, float speed) {
    uint32_t vtable = 0;
    if (!entity || !Read(entity, &vtable, 4) || vtable != base + placement::kPlayerPrimaryVtableRva) return false;
    __try {
        reinterpret_cast<void(__thiscall*)(void*, float)>(base + scenepartner::kSetAnimSpeedRva)(reinterpret_cast<void*>(static_cast<uintptr_t>(entity)), speed);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        InterlockedIncrement(&faults);
        return false;
    }
}
// AnimView (+0x194) -> inner (+0x40) -> +0x134, the clock the mirror module stops; read for the log only.
float Clock(uint32_t entity) {
    uint32_t view = 0, inner = 0;
    float v = -1.0f;
    if (!entity || !Read(entity + kAnimViewOffset, &view, 4) || !view || !Read(view + 0x40, &inner, 4) || !inner || !Read(inner + 0x134, &v, 4)) return -1.0f;
    return v >= 0.0f && v <= 8.0f ? v : -1.0f;
}

// --- tracks ---
struct Track {
    bool used = false, begun = false, stopping = false, ringing = false, ownBody = false, speedSet = false, resyncing = false, blocked = false, haveLast = false, loop = false;
    uint64_t key = 0;
    ea::Class cls = ea::kBot;
    uint32_t entity = 0, stateId = 0, audioId = 0;
    char who[48] = "", state[64] = "";
    const ea::Row* row = nullptr;
    std::shared_ptr<Clip> clip;
    IXAudio2SourceVoice* voice = nullptr;
    ea::Region region;
    ea::SyncPlan plan;
    double tau = 0.0, model = 1.0, speedHint = 0.0;   // animation seconds; its speed as the audio sees it
    uint64_t posBase = 0;
    float env = 0.0f, mixGain = 0.0f, distance = 0.0f, distGain = 1.0f, cutoff = 1.0f, rowGain = 1.0f, ratio = 1.0f, appliedScale = 1.0f, clockBefore = -1.0f, clockAfter = -1.0f;
    float last[3]{};
    ea::Why why = ea::kFull;
    bool leader = false, first = false;
    DWORD startedAt = 0, castAt = 0, driftAt = 0;
    unsigned resyncCount = 0, correctionCount = 0, duckCount = 0;
    double maxError = 0.0;
};
constexpr int kMaxTracks = 16;
Track tracks[kMaxTracks];
uint32_t lastSim = 0;
DWORD lastTick = 0;
uint64_t KeyFor(uint32_t token, uint8_t actor) { return (static_cast<uint64_t>(token) << 8) | actor; }
Track* Find(uint64_t key) {
    for (Track& t : tracks)
        if (t.used && !t.stopping && !t.ringing && t.key == key) return &t;
    return nullptr;
}
void Destroy(Track& t) {
    if (t.voice) t.voice->DestroyVoice();
    t = Track{};
}
void RestoreSpeed(Track& t) {
    if (!t.speedSet) return;
    t.speedSet = false;
    // Only while our speed is still on: a state the game set since keeps its own. When the clock
    // did not show our call, the emote's state still playing stands in for it.
    const bool clockKnown = t.clockAfter >= 0.0f && std::fabs(t.clockAfter - static_cast<float>(t.plan.speed)) < 0.002f;
    const float clock = Clock(t.entity);
    const bool ours = clockKnown ? clock >= 0.0f && std::fabs(clock - static_cast<float>(t.plan.speed)) < 0.002f : scenepartner::CurrentState(t.entity) == t.stateId;
    if (ours) SetSpeed(t.entity, 1.0f);
}

void Submit(Track& t, int64_t frame, HRESULT& hr, int& variant) {
    const Clip& c = *t.clip;
    const size_t total = c.pcm.Frames();
    XAUDIO2_BUFFER b{};
    b.AudioBytes = static_cast<UINT32>(c.pcm.samples.size() * sizeof(int16_t));
    b.pAudioData = reinterpret_cast<const BYTE*>(c.pcm.samples.data());
    b.PlayBegin = static_cast<UINT32>(frame);
    b.PlayLength = static_cast<UINT32>(total - static_cast<size_t>(frame));
    if (t.loop) {
        b.LoopBegin = static_cast<UINT32>(t.region.start);
        b.LoopLength = static_cast<UINT32>(t.region.length);
        b.LoopCount = XAUDIO2_LOOP_INFINITE;
    } else {
        b.Flags = XAUDIO2_END_OF_STREAM;
    }
    variant = 0;
    hr = t.voice->SubmitSourceBuffer(&b);
    if (FAILED(hr) && t.loop && t.region.start + t.region.length >= total) {
        b.LoopLength = 0;   // "to the end", should XAudio2 want the loop end inside the play region
        variant = 1;
        hr = t.voice->SubmitSourceBuffer(&b);
    }
    if (FAILED(hr)) {
        b.PlayBegin = b.PlayLength = 0;
        b.LoopBegin = b.LoopLength = 0;
        variant = 2;   // the whole file from its start: no offset, the drift check restarts it if needed
        hr = t.voice->SubmitSourceBuffer(&b);
    }
    if (variant) InterlockedIncrement(&submitFallbacks);
}
// A voice that starts `logical` frames into the sound's timeline (intro once, then the loop).
bool OpenVoice(Track& t, uint64_t logical, char* note, size_t size) {
    const Clip& c = *t.clip;
    const int64_t frame = ea::BufferFrame(logical, c.pcm.Frames(), t.region.start, t.region.length, t.loop);
    if (frame < 0) { std::snprintf(note, size, "past its end"); return false; }
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = static_cast<WORD>(c.pcm.channels);
    format.nSamplesPerSec = c.pcm.rate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = static_cast<WORD>(2 * c.pcm.channels);
    format.nAvgBytesPerSec = c.pcm.rate * format.nBlockAlign;
    HRESULT hr = voices::engine->CreateSourceVoice(&t.voice, &format, XAUDIO2_VOICE_USEFILTER, 2.0f);
    if (FAILED(hr) || !t.voice) {
        t.voice = nullptr;
        std::snprintf(note, size, "CreateSourceVoice failed %08lX", static_cast<unsigned long>(hr));
        return false;
    }
    t.appliedScale = -1.0f;   // a fresh voice plays at 1.0: the next tick sets the game's rate
    int variant = 0;
    Submit(t, frame, hr, variant);
    if (FAILED(hr)) {
        t.voice->DestroyVoice();
        t.voice = nullptr;
        std::snprintf(note, size, "SubmitSourceBuffer failed %08lX", static_cast<unsigned long>(hr));
        return false;
    }
    t.posBase = variant == 2 ? 0 : logical;
    t.ratio = 1.0f;
    t.voice->SetVolume(0.0f);
    hr = t.voice->Start(0);
    if (FAILED(hr)) {
        t.voice->DestroyVoice();
        t.voice = nullptr;
        std::snprintf(note, size, "Start failed %08lX", static_cast<unsigned long>(hr));
        return false;
    }
    std::snprintf(note, size, "from %.2f s (buffer frame %lld%s)", static_cast<double>(logical) / c.pcm.rate, static_cast<long long>(variant == 2 ? 0 : frame),
                  variant == 1 ? ", loop length 0" : variant == 2 ? ", WHOLE FILE: the offset buffer was refused" : "");
    return true;
}
double ExpectedSeconds(const Track& t) { return t.tau / (t.model > 0.01 ? t.model : 1.0); }

bool Begin(Track& t, DWORD now) {
    const Clip& c = *t.clip;
    t.region = RegionOf(c, t.row);
    t.plan = PlanOf(c, t.row, t.loop, t.region);
    char speedNote[96] = "";
    if (t.plan.ok) {
        InterlockedIncrement(&synced);
        if (t.ownBody) {
            t.clockBefore = Clock(t.entity);
            if (SetSpeed(t.entity, static_cast<float>(t.plan.speed))) {
                t.speedSet = true;
                t.model = t.plan.speed;
                InterlockedIncrement(&speedsSet);
                t.clockAfter = Clock(t.entity);
                std::snprintf(speedNote, sizeof(speedNote), "SetAnimSpeed %.3f, anim clock %.3f -> %.3f", t.plan.speed, t.clockBefore, t.clockAfter);
            } else {
                InterlockedIncrement(&speedsFailed);
                std::snprintf(speedNote, sizeof(speedNote), "SetAnimSpeed FAILED (body changed or fault), audio unsynced");
            }
        } else {
            // a ghost: the sender's speed comes with the animation; its packet says which
            t.model = t.speedHint > 0.0 ? t.speedHint : t.plan.speed;
            std::snprintf(speedNote, sizeof(speedNote), "ghost, speed %.3f %s", t.model, t.speedHint > 0.0 ? "from the packet" : "assumed (sender's was not known)");
            if (t.speedHint > 0.0 && std::fabs(t.speedHint - t.plan.speed) > 0.002)
                Line("%s: the sender's sync speed %.3f differs from %.3f here (another manifest or file?)", t.who, t.speedHint, t.plan.speed);
        }
    } else {
        InterlockedIncrement(&notSynced);
        t.model = t.ownBody || t.speedHint <= 0.0 ? 1.0 : t.speedHint;
    }
    const uint64_t logical = static_cast<uint64_t>(ExpectedSeconds(t) * c.pcm.rate);
    char note[128] = "";
    if (!OpenVoice(t, logical, note, sizeof(note))) {
        InterlockedIncrement(std::strcmp(note, "past its end") == 0 ? &tooLate : &voiceFailures);
        Line("%s: %s NOT played: %s", t.who, c.name.c_str(), note);
        RestoreSpeed(t);
        return false;
    }
    t.begun = true;
    t.driftAt = now + 500;
    InterlockedIncrement(&plays);
    Line("%s plays %s for %s (%s, %u ch %u Hz, %.2f s, decoded in %lu ms%s%s; %s %.3f..%.3f s (%s); %s: k=%d m=%d speed %.4f%s%s; %s; id %08X, row %d%%)",
         t.who, c.name.c_str(), t.state[0] ? t.state : "?", c.decoder, c.pcm.channels, c.pcm.rate, c.pcm.Seconds(), static_cast<unsigned long>(c.decodeMs),
         c.introNote.empty() ? "" : ", ", c.introNote.c_str(), t.loop ? "loop" : "once over", static_cast<double>(t.region.start) / c.pcm.rate,
         static_cast<double>(t.region.start + t.region.length) / c.pcm.rate, t.region.from, t.plan.ok ? "sync" : "no sync", t.plan.k, t.plan.m, t.plan.speed,
         t.plan.ok ? "" : ", ", t.plan.ok ? "" : t.plan.why, speedNote[0] ? speedNote : note, t.audioId, static_cast<int>(t.rowGain * 100.0f + 0.5f));
    if (speedNote[0]) Line("%s: started %s", t.who, note);
    return true;
}

// --- the API for runtime_coop_emotes.inc ---
// The id the start packet carries for a state; 0 when this machine has no file for it.
uint32_t IdFor(const char* state, uint32_t stateId) {
    if (!ready) return 0;
    const Pick p = PickFor(state, stateId);
    return p.file ? p.file->id : 0;
}
// The sync speed x 1000 when the file is decoded already (prefetched while the wheel showed it).
uint16_t SpeedHint(const char* state, uint32_t stateId, bool loop) {
    if (!ready) return 0;
    const Pick p = PickFor(state, stateId);
    if (!p.file) return 0;
    const std::shared_ptr<Clip> c = Find(p.path + "|" + p.introPath);
    if (!c || InterlockedCompareExchange(&c->state, 0, 0) != 1) return 0;
    const bool loops = Loops(p.row, loop);
    const ea::SyncPlan plan = PlanOf(*c, p.row, loops, RegionOf(*c, p.row));
    return static_cast<uint16_t>(std::lround((plan.ok ? plan.speed : 1.0) * 1000.0));
}
void Prefetch(const char* state, uint32_t stateId) {
    if (!ready) return;
    const Pick p = PickFor(state, stateId);
    if (p.file) Request(p.path, p.introPath, p.file->name, GetTickCount());
}
void Stop(uint64_t key, const char* why, bool letRing) {
    Track* t = Find(key);
    if (!t) return;
    RestoreSpeed(*t);
    InterlockedIncrement(&stops);
    const float clock = Clock(t->entity);
    if (t->begun)
        Line("%s: %s stops (%s) after %.1f s: %s, drift corrections %u, restarts %u, largest error %.0f ms, mix changes %u%s", t->who, t->clip ? t->clip->name.c_str() : "?",
             why, (GetTickCount() - t->startedAt) / 1000.0, letRing && !t->loop ? "rings out" : "fades out", t->correctionCount, t->resyncCount, t->maxError * 1000.0,
             t->duckCount, clock >= 0.0f && t->ownBody ? (clock == 1.0f ? ", anim clock back at 1" : ", anim clock not 1") : "");
    // the engine stands in the pause: a fade would only finish after it
    if (!t->begun || !voices::engineRunning) { Destroy(*t); return; }
    // a finished one-shot rings out only a short tail: a song longer than its clip (Free Flow:
    // 15.8 s song, 9.9 s gesture) went on for seconds after the dance had ended
    if (letRing && !t->loop && t->voice && t->clip && t->clip->pcm.rate) {
        XAUDIO2_VOICE_STATE s{};
        t->voice->GetState(&s, 0);
        const double left = t->clip->pcm.Seconds() - static_cast<double>(t->posBase + s.SamplesPlayed) / t->clip->pcm.rate;
        if (left > kRingOutMaxSeconds) {
            letRing = false;
            InterlockedIncrement(&ringCuts);
            Line("%s: %.1f s of the song were left after the clip: faded out instead of ringing", t->who, left);
        }
    }
    if (letRing && !t->loop) { t->ringing = true; InterlockedIncrement(&ringOuts); }
    else t->stopping = true;
}
void StopAll(const char* why) {
    bool any = false;
    for (Track& t : tracks) {
        if (!t.used) continue;
        RestoreSpeed(t);
        Destroy(t);
        any = true;
    }
    if (any) Line("all emote audio stopped at once (%s)", why);
}
// stateName may be null (a partner's state that is on no page here); packetId != 0 for a partner's emote.
void Start(uint64_t key, ea::Class cls, uint32_t entity, uint32_t stateId, const char* stateName, bool loop, bool fromPacket, uint32_t packetId, uint16_t packetSpeed,
           bool ownBody, const char* who) {
    if (!ready) return;
    InterlockedIncrement(&starts);
    if (Find(key)) Stop(key, "replaced", false);
    Pick p = PickFor(stateName, stateId);
    if (fromPacket) {
        if (!packetId) { InterlockedIncrement(&partnerSilent); return; }   // no file there, or an older plugin
        const File* f = FileWithId(packetId);
        if (!f) {
            if (p.file) {
                InterlockedIncrement(&partnerMismatch);
                Line("%s plays audio %08X for %s; here it is %s (id %08X): another file or size, silent here", who, packetId, stateName ? stateName : "?", p.file->name.c_str(),
                     p.file->id);
            } else {
                InterlockedIncrement(&partnerMissing);
                Line("%s plays audio %08X for %s (state %08X): no file with that name and size in %s, silent here", who, packetId, stateName ? stateName : "?", stateId,
                     audioFolder.c_str());
            }
            return;
        }
        if (f != p.file) { p.file = f; p.path = f->dir + "\\" + f->name; }
    } else if (!p.file) {
        InterlockedIncrement(&noFile);
        Line("%s: no audio for %s (%s)", who, stateName ? stateName : "?", p.tried);
        return;
    }
    Track* t = nullptr;
    for (Track& one : tracks)
        if (!one.used) { t = &one; break; }
    if (!t) { InterlockedIncrement(&dropped); Line("%s: all %d tracks in use, %s not played", who, kMaxTracks, p.file->name.c_str()); return; }
    *t = Track{};
    t->used = true;
    t->key = key;
    t->cls = cls;
    t->entity = entity;
    t->stateId = stateId;
    t->audioId = p.file->id;
    t->row = p.row;
    t->loop = Loops(p.row, loop);
    t->ownBody = ownBody;
    t->speedHint = packetSpeed ? packetSpeed / 1000.0 : 0.0;
    t->rowGain = p.row ? static_cast<float>(p.row->volume) / 100.0f : 1.0f;
    t->startedAt = GetTickCount();
    std::snprintf(t->who, sizeof(t->who), "%s", who ? who : "?");
    std::snprintf(t->state, sizeof(t->state), "%s", stateName ? stateName : "");
    t->clip = Request(p.path, p.introPath, p.file->name, t->startedAt);
}

// --- the tick ---
void Place(Track& t, DWORD now, const coop_marks::Camera& cam, bool haveCam, const float* ear, uint32_t self) {
    const unsigned in = t.clip->pcm.channels;
    const unsigned out = voices::outChannels;
    float matrix[XAUDIO2_MAX_AUDIO_CHANNELS * 2]{};
    if (t.cls == ea::kLocal) {
        t.distance = 0.0f;
        t.distGain = 1.0f;
        t.cutoff = 1.0f;
        const float centre[XAUDIO2_MAX_AUDIO_CHANNELS]{};
        ea::StereoMatrix(centre, out, in, 1.0f, matrix);
    } else {
        float at[3];
        if (t.entity && Read(t.entity + 0xC0, at, 12) && std::isfinite(at[0]) && std::isfinite(at[1]) && std::isfinite(at[2])) {
            at[1] += 1.0f;   // the pelvis
            std::memcpy(t.last, at, sizeof(at));
            t.haveLast = true;
        } else if (t.haveLast) {
            std::memcpy(at, t.last, sizeof(at));
        } else {
            t.distGain = 0.0f;
            t.distance = 1e9f;
            return;
        }
        const float dx = at[0] - ear[0], dy = at[1] - ear[1], dz = at[2] - ear[2];
        t.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (now - t.castAt >= 250) {
            t.castAt = now;
            t.blocked = voices::Blocked(ear, at, self, t.entity);
        }
        float dir[3] = {at[0] - (haveCam ? cam.pos[0] : ear[0]), at[1] - (haveCam ? cam.pos[1] : ear[1]), at[2] - (haveCam ? cam.pos[2] : ear[2])};
        float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (len < 1e-3f) { dir[0] = 0.0f; dir[1] = 0.0f; dir[2] = 1.0f; len = 1.0f; }
        for (float& v : dir) v /= len;
        const bool behind = haveCam && dir[0] * cam.axis[2][0] + dir[1] * cam.axis[2][1] + dir[2] * cam.axis[2][2] < -0.3f;
        const coop_voices::Hearing h = coop_voices::Hear(t.distance, t.blocked, -1.0f, behind, nearM, farM);
        t.distGain = t.begun && t.env > 0.0f ? coop_voices::Approach(t.distGain, h.gain, 0.08f) : h.gain;
        t.cutoff = coop_voices::Approach(t.cutoff, h.cutoff, 0.06f);
        float pan[XAUDIO2_MAX_AUDIO_CHANNELS]{};
        if (voices::calc && haveCam) {
            const float front[3] = {cam.axis[2][0], cam.axis[2][1], cam.axis[2][2]}, top[3] = {cam.axis[1][0], cam.axis[1][1], cam.axis[1][2]};
            X3DAUDIO_LISTENER listener{};
            listener.OrientFront = voices::Mirror(front);
            listener.OrientTop = voices::Mirror(top);
            X3DAUDIO_EMITTER emitter{};
            emitter.Position = voices::Mirror(dir);
            emitter.ChannelCount = 1;
            emitter.CurveDistanceScaler = 1.0f;
            X3DAUDIO_DSP_SETTINGS dsp{};
            dsp.SrcChannelCount = 1;
            dsp.DstChannelCount = out;
            dsp.pMatrixCoefficients = pan;
            voices::calc(voices::x3d, &listener, &emitter, X3DAUDIO_CALCULATE_MATRIX, &dsp);
        } else {
            for (unsigned c = 0; c < out && c < 2; ++c) pan[c] = 0.707f;
        }
        ea::StereoMatrix(pan, out, in, ea::WidthFor(t.distance, nearM), matrix);
    }
    if (!t.voice) return;
    t.voice->SetOutputMatrix(voices::master, in, out, matrix);
    XAUDIO2_FILTER_PARAMETERS filter{LowPassFilter, t.cutoff, 1.0f};
    t.voice->SetFilterParameters(&filter);
}
void ApplyVolume(Track& t) {
    const float slider = voices::followGameVolume ? (t.loop ? voices::gameVolumes.music : voices::gameVolumes.sfx) : 1.0f;
    t.voice->SetVolume(t.env * t.distGain * t.rowGain * volume * slider);
}
// How fast the game's clock runs against real time (the camera tools' slow motion, a slowed
// game), smoothed over about 0.3 s. The music plays at that rate times the drift correction, so a
// slowed game slows and lowers it like tape; before, only a 0.5 % nudge followed and the track
// was restarted again and again until the drift check gave up (30.11.).
float simScale = 1.0f;
volatile LONG scaleChanges = 0;
void ApplyRate(Track& t) {
    if (!t.voice) return;
    t.voice->SetFrequencyRatio(std::max(XAUDIO2_MIN_FREQ_RATIO, std::min(2.0f, t.ratio * simScale)));
    t.appliedScale = simScale;
}
void Drift(Track& t, DWORD now) {
    if (!t.voice || t.resyncing || static_cast<LONG>(now - t.driftAt) < 0) return;
    t.driftAt = now + 500;
    XAUDIO2_VOICE_STATE s{};
    t.voice->GetState(&s, 0);
    const double rate = t.clip->pcm.rate;
    const double err = static_cast<double>(t.posBase + s.SamplesPlayed) / rate - ExpectedSeconds(t);
    if (std::fabs(err) > t.maxError) t.maxError = std::fabs(err);
    if (ea::NeedsResync(err, 0.25) && t.resyncCount < 12) {
        t.resyncing = true;   // fade down, then a fresh voice at the right spot (Tick)
        ++t.resyncCount;
        InterlockedIncrement(&resyncs);
        if (t.resyncCount <= 3) Line("%s: audio %+.0f ms off the animation, restarting it at the right spot", t.who, err * 1000.0);
        return;
    }
    const float ratio = ea::DriftRatio(err, 0.005, 2.0);
    if (std::fabs(ratio - t.ratio) < 0.0002f) return;
    t.ratio = ratio;
    ApplyRate(t);
    ++t.correctionCount;
    InterlockedIncrement(&corrections);
}
void Resync(Track& t, DWORD now) {
    t.voice->DestroyVoice();
    t.voice = nullptr;
    t.resyncing = false;
    char note[128] = "";
    const uint64_t logical = static_cast<uint64_t>(ExpectedSeconds(t) * t.clip->pcm.rate);
    if (!OpenVoice(t, logical, note, sizeof(note))) {
        Line("%s: restart failed (%s), stopped", t.who, note);
        t.stopping = true;
        return;
    }
    t.driftAt = now + 500;
}
void MixNow() {
    ea::MixTrack m[kMaxTracks];
    int index[kMaxTracks], n = 0;
    for (int i = 0; i < kMaxTracks; ++i) {
        Track& t = tracks[i];
        if (!t.used || !t.begun || t.stopping || t.ringing) continue;
        ea::MixTrack& one = m[n];
        one.key = t.key;
        one.audioId = t.audioId;
        one.cls = t.cls;
        one.priority = t.row ? t.row->priority : 0;
        one.distance = t.distance;
        one.startedAt = t.startedAt;
        one.leaderBefore = t.leader;
        one.firstBefore = t.first;
        index[n++] = i;
    }
    ea::Mix(m, n, mix);
    for (int j = 0; j < n; ++j) {
        Track& t = tracks[index[j]];
        t.leader = m[j].leader;
        t.first = m[j].first;
        t.mixGain = m[j].gain;
        if (m[j].why != t.why || t.duckCount == 0) {
            if (t.duckCount) InterlockedIncrement(&duckChanges);
            if (m[j].why == ea::kDuplicate && t.why != ea::kDuplicate) InterlockedIncrement(&duplicates);
            if (++t.duckCount <= 6) Line("%s: %s -> %s (%.0f%%, %.1f m)", t.who, t.duckCount == 1 ? "starts" : ea::WhyName(t.why), ea::WhyName(m[j].why), m[j].gain * 100.0f, t.distance);
            t.why = m[j].why;
        }
    }
}
void TickGuarded(DWORD now) {
    const unsigned dt = lastTick ? static_cast<unsigned>(std::min<DWORD>(now - lastTick, 100)) : 0u;
    lastTick = now;
    const uint32_t sim = turret::SimMs();
    const uint32_t simDelta = lastSim && sim >= lastSim && sim - lastSim < 1000 ? sim - lastSim : 0;
    lastSim = sim;
    if (dt > 0) {
        const float inst = std::max(0.02f, std::min(2.0f, static_cast<float>(simDelta) / static_cast<float>(dt)));
        simScale += (inst - simScale) * std::min(1.0f, static_cast<float>(dt) / 300.0f);
    }
    coop_marks::Camera cam{};
    const bool haveCam = overlay::CameraNow(cam, 0, 0);
    const uint32_t self = LocalSlotZeroEntity();
    float ear[3]{};
    if (self && Read(self + 0xC0, ear, sizeof(ear))) ear[1] += 1.6f;
    else if (haveCam) std::memcpy(ear, cam.pos, sizeof(ear));
    for (Track& t : tracks) {
        if (!t.used) continue;
        t.tau += simDelta / 1000.0 * t.model;
        if (t.voice && t.begun && std::fabs(simScale - t.appliedScale) > 0.02f) {
            ApplyRate(t);
            InterlockedIncrement(&scaleChanges);
        }
        if (!t.begun && !t.stopping) {
            const LONG state = InterlockedCompareExchange(&t.clip->state, 0, 0);
            if (state == 2) {
                Line("%s: %s NOT played: %s", t.who, t.clip->path.c_str(), t.clip->error.c_str());
                Destroy(t);
            } else if (state == 1) {
                if (!Begin(t, now)) Destroy(t);
            } else if (now - t.startedAt > 15000) {
                Line("%s: %s still not decoded after 15 s, given up", t.who, t.clip->name.c_str());
                Destroy(t);
            }
            continue;
        }
        if (t.voice) {
            XAUDIO2_VOICE_STATE s{};
            t.voice->GetState(&s, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (!s.BuffersQueued) { Destroy(t); continue; }   // a one-shot played out
        }
    }
    for (Track& t : tracks)
        if (t.used && t.begun && t.voice) Place(t, now, cam, haveCam, ear, self);
    MixNow();
    for (Track& t : tracks) {
        if (!t.used || !t.begun) continue;
        if (!t.voice) { Destroy(t); continue; }
        const bool starting = now - t.startedAt < 600;
        const float target = t.stopping || t.resyncing ? 0.0f : t.ringing ? t.env : t.mixGain;
        t.env = ea::Fade(t.env, target, dt, t.resyncing ? 40u : t.stopping || starting ? fadeMs : duckFadeMs);
        if (t.stopping && t.env <= 0.0f) { Destroy(t); continue; }
        if (t.resyncing && t.env <= 0.0f) {
            Resync(t, now);
            if (t.stopping) { Destroy(t); continue; }
            Place(t, now, cam, haveCam, ear, self);
        }
        ApplyVolume(t);
        if (!t.stopping && !t.ringing) Drift(t, now);
    }
}
void Tick(DWORD now) {
    if (!ready) return;
    __try {
        TickGuarded(now);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (InterlockedIncrement(&faults) <= 3) gate::Event("emote audio: FAULT in the tick, code %08X", GetExceptionCode());
    }
}
// New files show up when the wheel opens (at most every 5 s).
void Rescan(DWORD now) {
    if (!ready || (scannedAt && now - scannedAt < 5000)) return;
    scannedAt = Stamp(now);
    const size_t before = files.size();
    Scan();
    if (files.size() != before) Line("audio folder now holds %zu file(s) (was %zu)", files.size(), before);
}

// --- setup ---
void Install(FILE* log, const std::string& ini) {
    enabled = GetPrivateProfileIntA("Emotes", "Audio", 1, ini.c_str()) != 0;
    if (!enabled) { std::fprintf(log, "emote audio off ([Emotes] Audio=0)\n"); return; }
    auto percent = [&](const char* key, int fallback, int low, int high) {
        const int v = GetPrivateProfileIntA("Emotes", key, fallback, ini.c_str());
        return v < low ? low : v > high ? high : v;
    };
    volume = percent("AudioVolume", 100, 0, 200) / 100.0f;
    nearM = static_cast<float>(percent("AudioNearM", 3, 1, 50));
    farM = static_cast<float>(percent("AudioFarM", 40, 5, 300));
    if (farM <= nearM) farM = nearM + 5.0f;
    mix.duckSelf = percent("AudioDuckSelf", 30, 0, 100) / 100.0f;
    mix.duckOthers = percent("AudioDuckOthers", 35, 0, 100) / 100.0f;
    mix.maxTracks = percent("AudioMaxTracks", 3, 1, 8);
    syncOn = GetPrivateProfileIntA("Emotes", "SyncAudio", 1, ini.c_str()) != 0;
    maxStretch = percent("MaxStretchPercent", 8, 0, 20) / 100.0f;
    fadeMs = static_cast<unsigned>(percent("AudioFadeMs", 150, 10, 2000));
    duckFadeMs = fadeMs + 100;
    cacheBytes = static_cast<size_t>(percent("AudioCacheMB", 96, 16, 512)) << 20;
    const size_t slash = ini.find_last_of("\\/");
    folder = (slash == std::string::npos ? std::string(".") : ini.substr(0, slash)) + "\\DS2United_emotes";
    audioFolder = folder + "\\audio";
    {
        char music[MAX_PATH]{};
        GetPrivateProfileStringA("Emotes", "MusicFolder", "Emotes_Music", music, sizeof(music), ini.c_str());
        const std::string pluginDir = slash == std::string::npos ? std::string(".") : ini.substr(0, slash);
        musicFolder = !music[0] ? std::string() : (std::strchr(music, ':') || music[0] == '\\') ? std::string(music) : pluginDir + "\\" + music;
    }
    manifestPath = folder + "\\emotes.tsv";
    std::string text;
    FILE* f = nullptr;
    if (fopen_s(&f, manifestPath.c_str(), "rb") == 0 && f) {
        char chunk[16384];
        size_t got = 0;
        while (text.size() < (8u << 20) && (got = std::fread(chunk, 1, sizeof(chunk), f)) > 0) text.append(chunk, got);
        std::fclose(f);
        manifestFound = true;
    }
    int bad = 0;
    rows = ea::ParseManifest(text, bad);
    rowIds.clear();
    for (const ea::Row& r : rows) {
        rowIds.push_back(coop_emotes::Sdbm(r.id.c_str()));
        rowIds.push_back(coop_emotes::Sdbm(("coop_emote_" + r.id).c_str()));
    }
    Scan();
    scannedAt = Stamp(GetTickCount());
    const bool device = voices::EnsureDevice(log);
    wake = device ? CreateEventA(nullptr, FALSE, FALSE, nullptr) : nullptr;
    const HANDLE thread = wake ? CreateThread(nullptr, 0, LoadThread, nullptr, 0, nullptr) : nullptr;
    if (thread) CloseHandle(thread);
    ready = device && thread;
    int withAudio = 0, synced0 = 0;
    for (const ea::Row& r : rows) {
        if (!r.audio.empty()) ++withAudio;
        if (ea::ClipSeconds(&r) > 0.0) ++synced0;
    }
    std::fprintf(log, "emote audio %s: folder %s, %zu file(s); manifest %s (%zu rows, %d with an audio file, %d with a clip length, %d unreadable); OGG %s, MP3 %s, WAV built in; "
                      "volume %.0f%% x the game's music slider (loops) or SFX slider (one-shots), near %.0f m far %.0f m; duck while you dance %.0f%%, others behind the first "
                      "%.0f%%, at most %d heard; sync %s within %.0f%%; fades %u/%u ms; cache %zu MB\n",
                 ready ? "on" : device ? "NOT on (no loader thread)" : "NOT on (no XAudio2 device)", audioFolder.c_str(), files.size(),
                 manifestFound ? manifestPath.c_str() : "absent (files by state name)", rows.size(), withAudio, synced0, bad,
                 emote_decode::HaveVorbis() ? "built in" : "NOT built in", emote_decode::HaveMp3() ? "built in" : "NOT built in", volume * 100.0f, nearM, farM,
                 mix.duckSelf * 100.0f, mix.duckOthers * 100.0f, mix.maxTracks, syncOn ? "on" : "off", maxStretch * 100.0f, fadeMs, duckFadeMs, cacheBytes >> 20);
    std::fprintf(log, "emote audio music folder %s: %zu name(s) recognised; FLAC %s\n", musicFolder.empty() ? "(off)" : musicFolder.c_str(), musicByKey.size(),
                 emote_decode::HaveFlac() ? "built in" : "NOT built in");
    for (size_t i = 0; i < files.size() && i < 12; ++i)
        std::fprintf(log, "emote audio file %s (%llu bytes, id %08X)\n", files[i].name.c_str(), static_cast<unsigned long long>(files[i].size), files[i].id);
    if (files.size() > 12) std::fprintf(log, "emote audio: %zu more file(s) not listed\n", files.size() - 12);
}
// One line per wheel entry at start: which file it would play.
void LogEntry(FILE* log, const char* label, const char* state, uint32_t id, bool loop) {
    if (!ready) return;
    const Pick p = PickFor(state, id);
    const bool loops = Loops(p.row, loop);
    if (p.file)
        std::fprintf(log, "emote audio %s (%s): %s, id %08X, %s%s%s, clip %.2f s%s\n", label, state, p.file->name.c_str(), p.file->id, loops ? "loop" : "once",
                     p.introPath.empty() ? "" : ", intro ", p.introPath.empty() ? "" : p.introPath.c_str(), ea::ClipSeconds(p.row),
                     ea::ClipSeconds(p.row) > 0.0 || !loops ? "" : " (unknown: no sync)");
    else
        std::fprintf(log, "emote audio %s (%s): none (%s)\n", label, state, p.tried);
}
void WriteDiagnostics(FILE* log) {
    if (!ready) return;
    const LONG sig = starts + noFile * 3 + partnerMissing * 5 + partnerMismatch * 7 + decodesOk * 11 + decodesFailed * 13 + plays * 17 + resyncs * 19 + duckChanges * 23 +
                     stops * 29 + faults * 31 + corrections / 20 * 37 + voiceFailures * 41 + partnerSilent * 43;
    static LONG last = -1;
    if (sig == last) return;
    last = sig;
    int live = 0, heard = 0;
    for (const Track& t : tracks)
        if (t.used) { ++live; if (t.mixGain > 0.0f && !t.stopping) ++heard; }
    std::fprintf(log, "emote audio starts=%ld plays=%ld no_file=%ld partner silent=%ld missing=%ld mismatch=%ld | decodes ok=%ld failed=%ld cache=%zu MB drops=%ld | "
                      "sync=%ld no_sync=%ld speed set=%ld failed=%ld corrections=%ld restarts=%ld | mix changes=%ld duplicates=%ld | stops=%ld ring_outs=%ld ring_cuts=%ld too_late=%ld "
                      "voice_failures=%ld submit_fallbacks=%ld dropped=%ld faults=%ld | tracks=%d heard=%d | game rate %.2f, rate changes=%ld\n",
                 starts, plays, noFile, partnerSilent, partnerMissing, partnerMismatch, decodesOk, decodesFailed, CacheBytes() >> 20, cacheDrops, synced, notSynced, speedsSet,
                 speedsFailed, corrections, resyncs, duckChanges, duplicates, stops, ringOuts, ringCuts, tooLate, voiceFailures, submitFallbacks, dropped, faults, live, heard,
                 simScale, scaleChanges);
}
}  // namespace emote_audio
