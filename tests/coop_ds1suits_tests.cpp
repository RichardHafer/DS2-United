// Dead Space 2 United by Richard Hafer.
// The DS1 suit table and its registration rules, checked without a game; also checks that
// bot::kSuits (runtime_coop_bot.inc) lists the same suits and still fits the bots' suit order.
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "../src/coop_bot_progress.h"
#include "../src/coop_ds1suits.h"

namespace {
using namespace coop_ds1suits;
int failures = 0;
void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

void Table() {
    Check(kCount == 11, "eleven DS1 suits");
    for (int i = 0; i < kCount; ++i) {
        Check(kSuits[i].guid[0] == 0x4453314Cu && kSuits[i].guid[1] == 0x554E4946u && kSuits[i].guid[3] == 0x53554954u, "GUID pattern");
        Check(kSuits[i].guid[2] == static_cast<uint32_t>(i + 1), "GUID numbering follows the build order");
        Check(IndexOf(kSuits[i].guid) == i, "IndexOf finds every suit");
        for (int k = 0; k < i; ++k) Check(std::string(kSuits[i].name) != kSuits[k].name, "names are unique");
    }
    const uint32_t engineering[4] = {0x30C9B946u, 0xE243D95Fu, 0x54544950u, 0x32303153u};
    Check(IndexOf(engineering) < 0, "the DS2 Engineering Suit is not a DS1 suit");
    Check(IndexOf(nullptr) < 0, "no GUID, no suit");
}

void Rules() {
    Check(Classify(3, false, false, -1) == Reg::Already, "listed before the call: already");
    Check(Classify(-1, false, false, -1) == Reg::NoRecord, "no record: failed");
    Check(Classify(-1, true, true, -1) == Reg::Faulted, "faulted call: failed");
    Check(Classify(-1, true, false, 5) == Reg::Registered, "listed after the call: registered");
    Check(Classify(-1, true, false, -1) == Reg::NotListed, "called but not listed: failed");
    Check(Usable(Reg::Already) && Usable(Reg::Registered) && !Usable(Reg::NoRecord) && !Usable(Reg::Faulted) && !Usable(Reg::NotListed), "usable states");
    Check(KitWearsDs1(true, true), "switch on and registered: DS1 level 1 RIG");
    Check(!KitWearsDs1(true, false), "not registered: Engineering Suit");
    Check(!KitWearsDs1(false, true), "switch off: Engineering Suit");
}

// Every DS1 suit appears in bot::kSuits with its GUID, and the table fits kMaxSuits.
void BotTable() {
    std::ifstream f("src/runtime_coop_bot.inc");
    if (!f) { Check(false, "src/runtime_coop_bot.inc readable (run from the repo root)"); return; }
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string text = ss.str();
    const size_t start = text.find("static const SuitInfo kSuits[] = {");
    const size_t end = text.find("};", start);
    Check(start != std::string::npos && end != std::string::npos, "kSuits found");
    if (start == std::string::npos || end == std::string::npos) return;
    const std::string table = text.substr(start, end - start);
    int rows = 0;
    for (size_t at = table.find("{\""); at != std::string::npos; at = table.find("{\"", at + 1)) ++rows;
    Check(rows <= coop_bot_progress::kMaxSuits, "kSuits fits the bots' suit order");
    Check(rows >= 23 + kCount, "kSuits keeps the 23 DS2 suits and adds the DS1 ones");
    for (int i = 0; i < kCount; ++i) {
        char row[160];
        std::snprintf(row, sizeof(row), "{\"%s\", {0x%08X, 0x%08X, 0x%08X, 0x%08X}}", kSuits[i].name, kSuits[i].guid[0], kSuits[i].guid[1], kSuits[i].guid[2],
                      kSuits[i].guid[3]);
        if (table.find(row) == std::string::npos) {
            std::printf("missing in kSuits: %s\n", row);
            Check(false, "every DS1 suit is in kSuits with the same name and GUID");
        }
    }
    // the DS1 rows come last, so the bit and index of every DS2 suit stays
    const size_t hacker = table.find("\"Hacker Suit\"");
    const size_t first = table.find(kSuits[0].name);
    Check(hacker != std::string::npos && first != std::string::npos && first > hacker, "DS1 suits after the last DS2 suit");
}

// Suit indices above 31 must survive the teammates mask in SuitOrder.
void HighIndices() {
    coop_bot_progress::Rng rng(7);
    int out[coop_bot_progress::kMaxSuits];
    const int fav[1] = {33};
    const int n = coop_bot_progress::SuitOrder(rng, 34, fav, 1, 14, 0, out, coop_bot_progress::kMaxSuits);
    Check(n == 33 && out[0] == 33, "a favourite at index 33 comes first");
    coop_bot_progress::Rng rng2(7);
    const int m = coop_bot_progress::SuitOrder(rng2, 34, fav, 1, 14, uint64_t{1} << 33, out, coop_bot_progress::kMaxSuits);
    Check(m == 33 && out[0] != 33 && out[m - 1] == 33, "a teammate's suit at index 33 goes last");
}
}  // namespace

int main() {
    Table();
    Rules();
    BotTable();
    HighIndices();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("coop_ds1suits_tests: all passed\n");
    return 0;
}
