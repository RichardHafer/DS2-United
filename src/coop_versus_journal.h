// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_profile_store.h"
#include "coop_versus_lifecycle.h"
#include <cstring>
#include <cstddef>

namespace coop_versus_journal {
constexpr uint32_t kMagic = 0x4A525356, kVersion = 1, kCapacity = 32, kRules = 64;
enum class Phase : uint8_t { Prepared = 1, CommitIntent, Awarded, Confirmed, Incomplete, Abandoned };
enum class Status { Ok, Missing, Busy, Io, Corrupt, Conflict, Unresolved, Full };
inline const char* Name(Status s) {
    switch (s) {
    case Status::Ok: return "ready"; case Status::Missing: return "missing"; case Status::Busy: return "profile busy";
    case Status::Io: return "journal I/O failed"; case Status::Corrupt: return "journal corrupt or wrong profile";
    case Status::Conflict: return "journal/profile conflict"; case Status::Unresolved: return "unresolved previous result";
    case Status::Full: return "journal pending capacity exhausted";
    }
    return "unknown";
}
#pragma pack(push, 1)
struct Rule { uint32_t key = 0; int32_t value = 0; };
struct Baseline { uint32_t xp = 0; uint64_t last = 0; uint32_t amount = 0; };
struct Record {
    uint64_t match = 0, digest = 0, rulesHash = 0;
    uint32_t hostToken = 0, sourceToken = 0;
    uint8_t own = 0, members = 0, host = 0;
    Phase phase = Phase::Prepared;
    int8_t winner[2]{-1, -1};
    uint8_t teams[8]{};
    int32_t scores[8][2]{};
    int32_t roundBonus = 0, sweepBonus = 0;
    uint32_t earned = 0, ruleCount = 0;
    Rule rules[kRules]{};
    Baseline before{};
};
struct File {
    uint32_t magic = kMagic, version = kVersion, count = 0;
    uint64_t binding = 0, generation = 0;
    Record records[kCapacity]{};
    uint64_t checksum = 0;
};
#pragma pack(pop)
inline std::string Path(const std::string& profile) { return profile + ".versus.journal"; }
inline uint64_t Binding(const std::string& profile) {
    if (profile.empty()) return 0;
    char full[32768]{};
    const DWORD n = GetFullPathNameA(profile.c_str(), sizeof(full), full, nullptr);
    if (!n || n >= sizeof(full)) return 0;
    coop_versus_lifecycle::Fingerprint64 hash;
    for (DWORD i = 0; i < n; ++i) {
        unsigned char c = static_cast<unsigned char>(full[i]);
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c == '/') c = '\\';
        hash.Byte(c);
    }
    return hash.Get();
}
inline uint64_t Checksum(const File& file) {
    coop_versus_lifecycle::Fingerprint64 hash;
    const auto* bytes = reinterpret_cast<const uint8_t*>(&file);
    for (size_t i = 0; i < offsetof(File, checksum); ++i) hash.Byte(bytes[i]);
    return hash.Get();
}
inline uint64_t RulesHash(const Rule* rules, uint32_t count) {
    coop_versus_lifecycle::Fingerprint64 hash;
    hash.U32(count);
    for (uint32_t i = 0; i < count; ++i) { hash.U32(rules[i].key); hash.U32(static_cast<uint32_t>(rules[i].value)); }
    return hash.Get();
}
inline bool Terminal(Phase p) { return p == Phase::Confirmed || p == Phase::Incomplete || p == Phase::Abandoned; }
inline bool Valid(const Record& r) {
    if (!r.match || !r.digest || !r.sourceToken || !r.hostToken || r.hostToken != static_cast<uint32_t>(r.match >> 32) ||
        r.host > 1 || r.own >= 8 || r.host != (r.own == 0) || !(r.members & (1u << r.own)) ||
        r.phase < Phase::Prepared || r.phase > Phase::Abandoned || !r.ruleCount || r.ruleCount > kRules ||
        RulesHash(r.rules, r.ruleCount) != r.rulesHash) return false;
    coop_versus_lifecycle::Result result;
    result.match = r.match; result.expected = r.members; result.own = r.own; result.scoringRules = r.rulesHash;
    result.winner[0] = r.winner[0]; result.winner[1] = r.winner[1];
    for (unsigned m = 0; m < 8; ++m)
        if ((r.members & (1u << m)) && !result.Capture(m, r.teams[m], r.scores[m][0], r.scores[m][1])) return false;
    return result.Freeze(r.roundBonus, r.sweepBonus) && result.earned == r.earned && result.Fingerprint() == r.digest;
}
inline Status Load(const std::string& profile, File& file) {
    const uint64_t binding = Binding(profile);
    if (!binding) return Status::Io;
    HANDLE handle = CreateFileA(Path(profile).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND ? Status::Missing : Status::Io;
    LARGE_INTEGER size{}; DWORD read = 0;
    const bool ok = GetFileSizeEx(handle, &size) && size.QuadPart == sizeof(file) && ReadFile(handle, &file, sizeof(file), &read, nullptr) && read == sizeof(file);
    CloseHandle(handle);
    if (!ok || file.magic != kMagic || file.version != kVersion || file.count > kCapacity ||
        file.binding != binding || file.checksum != Checksum(file)) return Status::Corrupt;
    unsigned pending = 0;
    for (unsigned i = 0; i < file.count; ++i) {
        if (!Valid(file.records[i])) return Status::Corrupt;
        pending += !Terminal(file.records[i].phase);
        for (unsigned j = 0; j < i; ++j) if (file.records[j].match == file.records[i].match) return Status::Corrupt;
    }
    return pending <= 1 ? Status::Ok : Status::Corrupt;
}
inline Status Store(const std::string& profile, File& file) {
    file.binding = Binding(profile);
    if (!file.binding) return Status::Io;
    ++file.generation;
    file.checksum = Checksum(file);
    const std::string path = Path(profile), temp = path + ".tmp";
    HANDLE handle = CreateFileA(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return Status::Io;
    DWORD written = 0;
    bool ok = WriteFile(handle, &file, sizeof(file), &written, nullptr) && written == sizeof(file) && FlushFileBuffers(handle);
    CloseHandle(handle);
    if (ok) ok = MoveFileExA(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) { DeleteFileA(temp.c_str()); return Status::Io; }
    return Status::Ok;
}
inline bool ReadBaseline(const std::string& profile, Baseline& out) {
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, profile.c_str());
    uint64_t xp = 0, last = 0, amount = 0;
    if (!coop_profile_store::ReadNumber(profile, "XP", xp) || xp > UINT32_MAX ||
        !coop_profile_store::ReadNumber(profile, "LastMatch", last, 16) ||
        !coop_profile_store::ReadNumber(profile, "LastMatchXP", amount) || amount > UINT32_MAX) return false;
    out = {static_cast<uint32_t>(xp), last, static_cast<uint32_t>(amount)};
    return true;
}
inline Record* Find(File& file, uint64_t match, uint64_t digest) {
    for (unsigned i = 0; i < file.count; ++i) if (file.records[i].match == match && file.records[i].digest == digest) return &file.records[i];
    return nullptr;
}
inline Status Ready(const std::string& profile) {
    coop_profile_store::Lock lock(profile);
    if (!lock) return Status::Busy;
    File file;
    const auto status = Load(profile, file);
    if (status == Status::Missing) return Status::Ok;
    if (status != Status::Ok) return status;
    for (unsigned i = 0; i < file.count; ++i) if (!Terminal(file.records[i].phase)) return Status::Unresolved;
    return Status::Ok;
}
inline Status Prepare(const std::string& profile, const coop_versus_lifecycle::Result& result,
                      const Rule* rules, uint32_t count, uint32_t sourceToken, bool host) {
    if (!result.frozen || !rules || !count || count > kRules) return Status::Conflict;
    coop_profile_store::Lock lock(profile);
    if (!lock) return Status::Busy;
    File file;
    auto status = Load(profile, file);
    if (status != Status::Ok && status != Status::Missing) return status;
    if (status == Status::Missing) file = File{};
    for (unsigned i = 0; i < file.count; ++i) {
        const auto& prior = file.records[i];
        if (prior.match == result.match) return prior.digest == result.Fingerprint() && prior.own == result.own &&
            prior.sourceToken == sourceToken && prior.phase == Phase::Prepared ? Status::Ok : Status::Conflict;
        if (!Terminal(prior.phase)) return Status::Unresolved;
    }
    if (file.count == kCapacity) {
        if (!Terminal(file.records[0].phase)) return Status::Full;
        for (unsigned i = 1; i < file.count; ++i) file.records[i - 1] = file.records[i];
        --file.count;
    }
    Record record;
    record.match = result.match; record.digest = result.Fingerprint(); record.rulesHash = result.scoringRules;
    record.hostToken = static_cast<uint32_t>(result.match >> 32); record.sourceToken = sourceToken;
    record.own = result.own; record.members = result.expected; record.host = host ? 1 : 0;
    std::memcpy(record.teams, result.teams, sizeof(record.teams));
    std::memcpy(record.scores, result.scores, sizeof(record.scores));
    std::memcpy(record.winner, result.winner, sizeof(record.winner));
    record.roundBonus = result.roundBonus; record.sweepBonus = result.sweepBonus; record.earned = result.earned;
    record.ruleCount = count;
    std::memcpy(record.rules, rules, count * sizeof(Rule));
    if (!Valid(record) || !ReadBaseline(profile, record.before)) return Status::Conflict;
    file.records[file.count++] = record;
    return Store(profile, file);
}
inline Status SetPhase(const std::string& profile, uint64_t match, uint64_t digest, Phase next) {
    coop_profile_store::Lock lock(profile);
    if (!lock) return Status::Busy;
    File file;
    auto status = Load(profile, file);
    if (status != Status::Ok) return status;
    auto* record = Find(file, match, digest);
    if (!record) return Status::Conflict;
    if (record->phase == next) return Status::Ok;
    const bool allowed = (record->phase == Phase::Prepared && next == Phase::CommitIntent) ||
        (record->phase == Phase::Prepared && record->host && next == Phase::Abandoned) ||
        (record->phase == Phase::Awarded && (next == Phase::Confirmed || next == Phase::Incomplete));
    if (!allowed) return Status::Conflict;
    record->phase = next;
    return Store(profile, file);
}
template<class Award>
Status Apply(const std::string& profile, uint64_t match, uint64_t digest, Award award, coop_profile_store::AwardResult& outcome) {
    coop_profile_store::Lock lock(profile);
    if (!lock) return Status::Busy;
    File file;
    auto status = Load(profile, file);
    if (status != Status::Ok) return status;
    auto* record = Find(file, match, digest);
    if (!record) return Status::Conflict;
    if (record->phase == Phase::Awarded || record->phase == Phase::Confirmed || record->phase == Phase::Incomplete) {
        outcome = coop_profile_store::AwardResult::AlreadyApplied;
        return Status::Ok;
    }
    if (record->phase != Phase::CommitIntent) return Status::Unresolved;
    Baseline current;
    if (!ReadBaseline(profile, current)) return Status::Conflict;
    const bool already = current.last == record->match && current.amount == record->earned;
    const bool unchanged = current.xp == record->before.xp && current.last == record->before.last && current.amount == record->before.amount;
    if (!already && !unchanged) return Status::Conflict;
    outcome = award(record->match, record->earned);
    if (outcome != coop_profile_store::AwardResult::Applied && outcome != coop_profile_store::AwardResult::AlreadyApplied) return Status::Conflict;
    record->phase = Phase::Awarded;
    return Store(profile, file);
}
template<class Award>
Status Recover(const std::string& profile, Award award) {
    coop_profile_store::Lock lock(profile);
    if (!lock) return Status::Busy;
    File file;
    auto status = Load(profile, file);
    if (status == Status::Missing) return Status::Ok;
    if (status != Status::Ok) return status;
    for (unsigned i = 0; i < file.count; ++i) {
        const auto record = file.records[i];
        if (Terminal(record.phase)) continue;
        if (record.phase == Phase::Prepared) return record.host ? SetPhase(profile, record.match, record.digest, Phase::Abandoned) : Status::Unresolved;
        if (record.phase == Phase::CommitIntent) {
            coop_profile_store::AwardResult outcome = coop_profile_store::AwardResult::Failed;
            status = Apply(profile, record.match, record.digest, award, outcome);
            if (status != Status::Ok) return status;
        }
        return SetPhase(profile, record.match, record.digest, Phase::Incomplete);
    }
    return Status::Ok;
}
} // namespace coop_versus_journal
