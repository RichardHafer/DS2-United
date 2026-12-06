// Dead Space 2 United by Richard Hafer.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/coop_versus_journal.h"
#include <cassert>
#include <thread>
#include <cstdio>

namespace j = coop_versus_journal;
namespace p = coop_profile_store;
using Result = coop_versus_lifecycle::Result;
constexpr j::Rule rules[]{{11, 400}, {12, 100}};
static Result Snapshot(uint32_t serial, unsigned own = 0) {
    Result r;
    r.match = (uint64_t{0xABC123} << 32) | serial;
    r.expected = 3; r.own = static_cast<uint8_t>(own);
    r.winner[0] = 0; r.winner[1] = 1;
    r.scoringRules = j::RulesHash(rules, 2);
    assert(r.Capture(0, 0, 100, 200) && r.Capture(1, 1, 200, 300) && r.Freeze(1000, 2000));
    return r;
}
struct Fixture {
    std::string path;
    unsigned calls = 0;
    explicit Fixture(const char* label) {
        char temp[MAX_PATH]{};
        assert(GetTempPathA(MAX_PATH, temp));
        path = std::string(temp) + "united_journal_" + std::to_string(GetCurrentProcessId()) + "_" + label + ".ini";
        Clean();
        assert(p::WriteValue(path, "Profile", "XP", "100"));
    }
    ~Fixture() { Clean(); }
    void Clean() {
        DeleteFileA(path.c_str()); DeleteFileA((path + ".award.tmp").c_str());
        DeleteFileA(j::Path(path).c_str()); DeleteFileA((j::Path(path) + ".tmp").c_str());
    }
    p::AwardResult Award(uint64_t match, uint32_t amount) { ++calls; uint32_t xp = 0; return p::Award(path, match, amount, xp); }
    auto Callback() { return [this](uint64_t match, uint32_t amount) { return Award(match, amount); }; }
    uint32_t Xp() { j::Baseline b; assert(j::ReadBaseline(path, b)); return b.xp; }
    void Prepare(const Result& r) { assert(j::Prepare(path, r, rules, 2, 99, r.own == 0) == j::Status::Ok); }
    void Intent(const Result& r) { assert(j::SetPhase(path, r.match, r.Fingerprint(), j::Phase::CommitIntent) == j::Status::Ok); }
    void Apply(const Result& r) { p::AwardResult outcome{}; assert(j::Apply(path, r.match, r.Fingerprint(), Callback(), outcome) == j::Status::Ok); }
    j::File Read() { j::File f; assert(j::Load(path, f) == j::Status::Ok); return f; }
};
static void SubprocessRecovery(const std::string& path, j::Status expected) {
    char exe[MAX_PATH]{};
    assert(GetModuleFileNameA(nullptr, exe, MAX_PATH));
    std::string command = std::string("\"") + exe + "\" recover \"" + path + "\" " + std::to_string(static_cast<unsigned>(expected));
    STARTUPINFOA startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    assert(CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process));
    assert(WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0);
    DWORD status = 1;
    assert(GetExitCodeProcess(process.hProcess, &status) && !status);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
}
int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "recover") {
        const auto status = j::Recover(argv[2], [&](uint64_t match, uint32_t amount) { uint32_t xp = 0; return p::Award(argv[2], match, amount, xp); });
        return static_cast<unsigned>(status) == static_cast<unsigned>(std::strtoul(argv[3], nullptr, 10)) ? 0 : 1;
    }
    const Result host = Snapshot(1), client = Snapshot(2, 1);
    {
        Fixture f("prepared_host"); f.Prepare(host);
        SubprocessRecovery(f.path, j::Status::Ok);
        assert(f.Xp() == 100 && f.Read().records[0].phase == j::Phase::Abandoned);
    }
    {
        Fixture f("prepared_client"); f.Prepare(client);
        SubprocessRecovery(f.path, j::Status::Unresolved);
        assert(f.Xp() == 100 && j::Ready(f.path) == j::Status::Unresolved);
        assert(j::Prepare(f.path, Snapshot(3), rules, 2, 99, true) == j::Status::Unresolved);
        p::AwardResult outcome{};
        assert(j::Apply(f.path, client.match, client.Fingerprint(), f.Callback(), outcome) == j::Status::Unresolved && !f.calls);
    }
    {
        Fixture f("intent"); f.Prepare(host); f.Intent(host);
        SubprocessRecovery(f.path, j::Status::Ok);
        const auto xp = f.Xp();
        assert(xp == 100 + host.earned && f.Read().records[0].phase == j::Phase::Incomplete);
        SubprocessRecovery(f.path, j::Status::Ok);
        assert(f.Xp() == xp);
    }
    {
        Fixture f("client_intent"); f.Prepare(client); f.Intent(client);
        SubprocessRecovery(f.path, j::Status::Ok);
        assert(f.Xp() == 100 + client.earned && f.Read().records[0].own == 1);
        SubprocessRecovery(f.path, j::Status::Ok);
        assert(f.Xp() == 100 + client.earned);
    }
    {
        Fixture f("award_before_journal"); f.Prepare(host); f.Intent(host);
        HANDLE blocked = CreateFileA(j::Path(f.path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(blocked != INVALID_HANDLE_VALUE);
        p::AwardResult outcome{};
        assert(j::Apply(f.path, host.match, host.Fingerprint(), f.Callback(), outcome) == j::Status::Io);
        assert(outcome == p::AwardResult::Applied && f.Xp() == 100 + host.earned);
        CloseHandle(blocked);
        assert(f.Read().records[0].phase == j::Phase::CommitIntent);
        SubprocessRecovery(f.path, j::Status::Ok);
        assert(f.Xp() == 100 + host.earned && f.Read().records[0].phase == j::Phase::Incomplete);
    }
    {
        Fixture f("award_before_ack"); f.Prepare(host); f.Intent(host); f.Apply(host);
        assert(f.Read().records[0].phase == j::Phase::Awarded);
        SubprocessRecovery(f.path, j::Status::Ok);
        assert(f.Xp() == 100 + host.earned && f.Read().records[0].phase == j::Phase::Incomplete);
    }
    {
        Fixture f("conflict"); f.Prepare(host);
        Result changed = host; ++changed.scores[1][0];
        assert(j::Prepare(f.path, changed, rules, 2, 99, true) == j::Status::Conflict);
        assert(j::Prepare(f.path, host, rules, 2, 100, true) == j::Status::Conflict);
        f.Intent(host);
        const auto oldIntent = f.Read();
        f.Apply(host);
        assert(j::SetPhase(f.path, host.match, host.Fingerprint(), j::Phase::Confirmed) == j::Status::Ok);
        uint32_t xp = 0;
        assert(p::Award(f.path, host.match + 1, 77, xp) == p::AwardResult::Applied);
        auto stale = oldIntent;
        assert(j::Store(f.path, stale) == j::Status::Ok);
        SubprocessRecovery(f.path, j::Status::Conflict);
        assert(f.Xp() == xp);
    }
    {
        Fixture f("corrupt"), other("other_profile"); f.Prepare(host); f.Intent(host);
        assert(CopyFileA(j::Path(f.path).c_str(), j::Path(other.path).c_str(), FALSE));
        SubprocessRecovery(other.path, j::Status::Corrupt);
        assert(other.Xp() == 100);
        auto original = f.Read();
        auto damaged = original;
        ++damaged.records[0].scores[0][0];
        HANDLE damagedFile = CreateFileA(j::Path(f.path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(damagedFile != INVALID_HANDLE_VALUE); DWORD damagedBytes = 0;
        assert(WriteFile(damagedFile, &damaged, sizeof(damaged), &damagedBytes, nullptr)); CloseHandle(damagedFile);
        SubprocessRecovery(f.path, j::Status::Corrupt);
        assert(f.Xp() == 100);
        assert(j::Store(f.path, original) == j::Status::Ok);
        auto wrongSource = original;
        ++wrongSource.records[0].hostToken;
        assert(j::Store(f.path, wrongSource) == j::Status::Ok);
        SubprocessRecovery(f.path, j::Status::Corrupt);
        assert(j::Store(f.path, original) == j::Status::Ok);
        // A torn uncommitted temp file cannot replace the valid journal.
        HANDLE temp = CreateFileA((j::Path(f.path) + ".tmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(temp != INVALID_HANDLE_VALUE); DWORD written = 0;
        assert(WriteFile(temp, "torn", 4, &written, nullptr)); CloseHandle(temp);
        SubprocessRecovery(f.path, j::Status::Ok);
        const auto xp = f.Xp();
        HANDLE torn = CreateFileA(j::Path(f.path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(torn != INVALID_HANDLE_VALUE);
        assert(WriteFile(torn, "torn", 4, &written, nullptr)); CloseHandle(torn);
        SubprocessRecovery(f.path, j::Status::Corrupt);
        assert(f.Xp() == xp);
    }
    {
        Fixture f("history");
        for (unsigned serial = 1; serial <= j::kCapacity + 2; ++serial) {
            const auto r = Snapshot(serial); f.Prepare(r); f.Intent(r); f.Apply(r);
            assert(j::SetPhase(f.path, r.match, r.Fingerprint(), j::Phase::Confirmed) == j::Status::Ok);
        }
        const auto history = f.Read();
        assert(history.count == j::kCapacity && history.records[0].match == Snapshot(3).match);
        const auto pending = Snapshot(100); f.Prepare(pending);
        assert(j::Prepare(f.path, Snapshot(101), rules, 2, 99, true) == j::Status::Unresolved);
        assert(f.Read().records[j::kCapacity - 1].match == pending.match);
    }
    {
        Fixture f("busy");
        p::Lock lock(f.path); assert(lock);
        j::Status result = j::Status::Ok;
        std::thread thread([&] { result = j::Prepare(f.path, host, rules, 2, 99, true); });
        thread.join();
        assert(result == j::Status::Busy);
    }
    std::puts("Versus journal: crash recovery, idempotent award, unresolved prepare, stale replay, corruption, binding, history and locking passed");
}
