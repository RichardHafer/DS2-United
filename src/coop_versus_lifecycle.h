// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cstdint>

namespace coop_versus_lifecycle {
struct Fingerprint64 {
    uint64_t value = 14695981039346656037ull;
    void Byte(uint8_t v) { value = (value ^ v) * 1099511628211ull; }
    void U32(uint32_t v) { for (unsigned i = 0; i < 4; ++i) Byte(static_cast<uint8_t>(v >> (8 * i))); }
    void U64(uint64_t v) { U32(static_cast<uint32_t>(v)); U32(static_cast<uint32_t>(v >> 32)); }
    uint64_t Get() const { return value ? value : 1; }
};
struct Result {
    uint64_t match = 0;
    uint64_t scoringRules = 0;
    int32_t roundBonus = 0, sweepBonus = 0;
    uint8_t expected = 0, captured = 0, own = 0;
    int8_t winner[2]{-1, -1};
    uint8_t teams[8]{};
    int32_t scores[8][2]{};
    bool frozen = false;
    uint32_t earned = 0;
    bool Capture(unsigned machine, unsigned team, int32_t first, int32_t second) {
        if (frozen || machine >= 8 || team > 1 || !(expected & (1u << machine)) || (captured & (1u << machine))) return false;
        teams[machine] = static_cast<uint8_t>(team);
        scores[machine][0] = first;
        scores[machine][1] = second;
        captured |= static_cast<uint8_t>(1u << machine);
        return true;
    }
    int64_t Total(unsigned machine) const { return static_cast<int64_t>(scores[machine][0]) + scores[machine][1]; }
    bool Freeze(int32_t roundWin, int32_t bothRounds) {
        if (frozen || !expected || captured != expected || own >= 8 || !(expected & (1u << own)) ||
            winner[0] < 0 || winner[0] > 1 || winner[1] < 0 || winner[1] > 1) return false;
        const unsigned won = (teams[own] == winner[0]) + ((teams[own] ^ 1) == winner[1]);
        const int64_t total = Total(own) + static_cast<int64_t>(won) * roundWin + (won == 2 ? static_cast<int64_t>(bothRounds) : 0);
        earned = total <= 0 ? 0u : total > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(total);
        roundBonus = roundWin;
        sweepBonus = bothRounds;
        frozen = true;
        return true;
    }
    uint64_t Fingerprint() const {
        if (!frozen) return 0;
        Fingerprint64 hash;
        hash.U32(0x31525356); // VSR1: fixed byte order, no names or local award.
        hash.U64(match);
        hash.Byte(expected);
        hash.Byte(static_cast<uint8_t>(winner[0]));
        hash.Byte(static_cast<uint8_t>(winner[1]));
        hash.U64(scoringRules);
        hash.U32(static_cast<uint32_t>(roundBonus));
        hash.U32(static_cast<uint32_t>(sweepBonus));
        for (unsigned machine = 0; machine < 8; ++machine) {
            if (!(expected & (1u << machine))) continue;
            hash.Byte(static_cast<uint8_t>(machine));
            hash.Byte(teams[machine]);
            hash.U32(static_cast<uint32_t>(scores[machine][0]));
            hash.U32(static_cast<uint32_t>(scores[machine][1]));
        }
        return hash.Get();
    }
};
struct Participants {
    uint8_t expected = 0, ready = 0;
    bool Mark(unsigned machine) {
        if (machine >= 8 || !(expected & (1u << machine))) return false;
        ready |= static_cast<uint8_t>(1u << machine);
        return true;
    }
    bool Complete() const { return expected && (ready & expected) == expected; }
    uint8_t Missing() const { return static_cast<uint8_t>(expected & ~ready); }
};

enum class FinishPhase : uint8_t { Idle, Preparing, Committed, Confirmed };
struct Finish {
    FinishPhase phase = FinishPhase::Idle;
    Participants prepared{}, persisted{};
    uint32_t beganAt = 0;
    uint64_t resultDigest = 0;
    bool Begin(uint8_t members, uint32_t now, uint64_t digest = 0) {
        if (!members || phase != FinishPhase::Idle) return false;
        phase = FinishPhase::Preparing;
        prepared.expected = persisted.expected = members;
        beganAt = now;
        resultDigest = digest;
        return true;
    }
    bool Ready(unsigned machine, uint64_t digest = 0) {
        return phase == FinishPhase::Preparing && resultDigest == digest && prepared.Mark(machine);
    }
    bool Commit() {
        if (phase != FinishPhase::Preparing || !prepared.Complete()) return false;
        phase = FinishPhase::Committed;
        return true;
    }
    bool Done(unsigned machine) { return phase == FinishPhase::Committed && persisted.Mark(machine); }
    bool Confirm() {
        if (phase != FinishPhase::Committed || !persisted.Complete()) return false;
        phase = FinishPhase::Confirmed;
        return true;
    }
    bool HasCommitted() const { return phase == FinishPhase::Committed || phase == FinishPhase::Confirmed; }
};
} // namespace coop_versus_lifecycle
