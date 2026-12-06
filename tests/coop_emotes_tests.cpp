// Dead Space 2 United by Richard Hafer.
// Emote wheel: INI pages, stick and mouse to a slot, standing still, page cycling, the wheel's
// open, select and release rules, why an emote ends, bot joins and the packet.
#include <cmath>
#include <cstdio>
#include <cstring>
#include "../src/coop_emotes.h"

using namespace coop_emotes;

namespace {
int failures = 0, checks = 0;
void Check(bool ok, const char* what, int line) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL line %d: %s\n", line, what); }
}
#define CHECK(x) Check((x), #x, __LINE__)

void Hash() {
    // the engine lowers A-Z only; same values as HashString_SDBM and tools/ds2_bnk.py sdbm
    CHECK(Sdbm("unarmed_s_baseidle") == Sdbm("UNARMED_S_BASEIDLE"));
    CHECK(Sdbm("") == 0);
    CHECK(Sdbm("a") == 97);
    CHECK(Sdbm("ab") == 97u * 65599u + 98u);
}

void Pages() {
    Page p;
    char error[96];
    CHECK(ParsePage("Placeholders|Casual:unarmed_s_baseidle_casual:loop, Listen:pc_earpiece_listen", p, error, sizeof(error)) == 0);
    CHECK(std::strcmp(p.name, "Placeholders") == 0);
    CHECK(p.count == 2);
    CHECK(std::strcmp(p.entries[0].label, "Casual") == 0 && p.entries[0].loop);
    CHECK(p.entries[0].id == Sdbm("unarmed_s_baseidle_casual"));
    CHECK(std::strcmp(p.entries[1].state, "pc_earpiece_listen") == 0 && !p.entries[1].loop);
    CHECK(!Filled(p.entries[2]));
    // empty slots keep the positions of the ones after them
    CHECK(ParsePage("Mocap|-, , Wave:coop_emote_wave:once", p, error, sizeof(error)) == 0);
    CHECK(p.count == 1 && !Filled(p.entries[0]) && !Filled(p.entries[1]) && Filled(p.entries[2]));
    // a bad entry is reported and skipped, the rest is read
    CHECK(ParsePage("X|Bad, Good:coop_emote_good, Worse:has space:loop, Odd:ok_state:sometimes", p, error, sizeof(error)) == 3);
    CHECK(p.count == 1 && Filled(p.entries[1]) && error[0] != 0);
    // a page name only, or nothing
    CHECK(ParsePage("Empty", p, error, sizeof(error)) == 0 && p.count == 0 && std::strcmp(p.name, "Empty") == 0);
    CHECK(ParsePage("", p, error, sizeof(error)) == 0 && p.count == 0);
    CHECK(ParsePage(nullptr, p, error, sizeof(error)) == 0);
    // more than eight entries: the rest is ignored
    CHECK(ParsePage("Many|a:s1,b:s2,c:s3,d:s4,e:s5,f:s6,g:s7,h:s8,i:s9", p, error, sizeof(error)) == 0 && p.count == 8);
    // no label: the state name stands in
    CHECK(ParsePage("L| :coop_emote_bow", p, error, sizeof(error)) == 0 && std::strcmp(p.entries[0].label, "coop_emote_bow") == 0);
    // too long a state name
    char longText[200];
    std::snprintf(longText, sizeof(longText), "L|x:%070d", 0);
    CHECK(ParsePage(longText, p, error, sizeof(error)) == 1 && p.count == 0);
}

void Cycling() {
    Page pages[4]{};
    char error[64];
    ParsePage("A|x:s1", pages[0], error, sizeof(error));
    ParsePage("B", pages[1], error, sizeof(error));
    ParsePage("C|y:s2", pages[2], error, sizeof(error));
    CHECK(CyclePage(0, 1, pages, 4) == 2);    // B and the unset page 4 have no entries
    CHECK(CyclePage(2, 1, pages, 4) == 0);    // wraps
    CHECK(CyclePage(0, -1, pages, 4) == 2);
    CHECK(CyclePage(2, -1, pages, 4) == 0);
    Page one[2]{};
    ParsePage("Only|x:s1", one[0], error, sizeof(error));
    CHECK(CyclePage(0, 1, one, 2) == 0);
    CHECK(FirstUsablePage(pages, 4) == 0);
    Page none[2]{};
    CHECK(CyclePage(1, 1, none, 2) == 1 && FirstUsablePage(none, 2) == 0);
}

void Sectors() {
    CHECK(SectorOf(0.0f, 1.0f, 8, 0.5f) == 0);    // up
    CHECK(SectorOf(1.0f, 1.0f, 8, 0.5f) == 1);    // up right
    CHECK(SectorOf(1.0f, 0.0f, 8, 0.5f) == 2);    // right
    CHECK(SectorOf(0.0f, -1.0f, 8, 0.5f) == 4);   // down
    CHECK(SectorOf(-1.0f, 0.0f, 8, 0.5f) == 6);   // left
    CHECK(SectorOf(-1.0f, 1.0f, 8, 0.5f) == 7);
    CHECK(SectorOf(-0.05f, 1.0f, 8, 0.5f) == 0);  // just left of the top still slot 0
    CHECK(SectorOf(0.1f, 0.1f, 8, 0.5f) == -1);   // dead zone
    CHECK(SectorOf(0.0f, 0.0f, 8, 0.0f) == 0 || SectorOf(0.0f, 0.0f, 8, 0.0f) == -1);
    CHECK(SectorOf(NAN, 1.0f, 8, 0.5f) == -1);
    CHECK(SectorOf(1.0f, 0.0f, 4, 0.5f) == 1 && SectorOf(0.0f, -1.0f, 4, 0.5f) == 2);
    // the boundary between two slots at 22.5 degrees
    const float a = 22.5f * 3.14159265f / 180.0f;
    CHECK(SectorOf(std::sin(a - 0.01f), std::cos(a - 0.01f), 8, 0.1f) == 0);
    CHECK(SectorOf(std::sin(a + 0.01f), std::cos(a + 0.01f), 8, 0.1f) == 1);
    float dx = 0, dy = 0;
    SectorDirection(2, 8, dx, dy);
    CHECK(std::fabs(dx - 1.0f) < 1e-4f && std::fabs(dy) < 1e-4f);
    SectorDirection(0, 8, dx, dy);
    CHECK(std::fabs(dx) < 1e-4f && std::fabs(dy + 1.0f) < 1e-4f);   // screen y down: up is -1
}

void Mouse() {
    MouseVector m;
    float dx = 0, dy = 0;
    m.Update(100, 100, 50, dx, dy);
    CHECK(dx == 0 && dy == 0);
    m.Update(130, 100, 50, dx, dy);
    CHECK(dx == 30 && dy == 0);
    m.Update(400, 100, 50, dx, dy);   // far right: the anchor follows
    CHECK(std::fabs(dx - 50) < 1e-3f && std::fabs(dy) < 1e-3f);
    m.Update(340, 100, 50, dx, dy);   // back 60 px: now left of the anchor
    CHECK(dx < 0);
    m.Reset(0, 0);
    m.Update(0, -40, 50, dx, dy);
    CHECK(dy == -40);
}

void Standing() {
    Still s;
    const float a[3] = {0, 0, 0};
    CHECK(!s.Update(a, 1000, false, 0.3f, 100));
    CHECK(!s.Update(a, 1050, false, 0.3f, 100));
    CHECK(s.Update(a, 1100, false, 0.3f, 100));   // 0.1 s counts
    const float walk[3] = {0.05f, 0, 0};           // 5 cm in 16 ms: 3 m/s
    CHECK(!s.Update(walk, 1116, false, 0.3f, 100));
    CHECK(!s.Update(walk, 1200, false, 0.3f, 100));
    CHECK(s.Update(walk, 1216, false, 0.3f, 100));
    CHECK(!s.Update(walk, 1230, true, 0.3f, 100));  // a held movement key
    CHECK(s.Update(walk, 1400, false, 0.3f, 100));
    const float drift[3] = {0.051f, 0, 0};          // 1 mm in 16 ms: 0.06 m/s, standing
    CHECK(s.Update(drift, 1416, false, 0.3f, 100));
    const float fall[3] = {0.051f, -0.05f, 0};      // 5 cm down in 16 ms
    CHECK(!s.Update(fall, 1432, false, 0.3f, 100));
    const float tele[3] = {10, -0.05f, 0};          // 10 m after a long gap: a teleport
    CHECK(!s.Update(tele, 5000, false, 0.3f, 100));
    CHECK(s.Update(tele, 5000, false, 0.3f, 0) || s.StillFor(5000) == 0);
    // the same tick twice changes nothing
    Still t;
    t.Update(a, 0, false, 0.3f, 100);
    CHECK(!t.Update(walk, 0, false, 0.3f, 100));
    CHECK(t.Update(a, 150, false, 0.3f, 100));   // the sample of tick 0 was ignored: no motion seen
    const float step[3] = {0.05f, 0, 0};
    CHECK(!t.Update(step, 300, false, 0.3f, 100));   // 5 cm in 150 ms: 0.33 m/s, moving
    CHECK(t.Update(step, 400, false, 0.3f, 100));
}

struct Rig {
    Page pages[kMaxPages]{};
    Wheel w;
    Rig() {
        char error[64];
        ParsePage("One|a:s_a,b:s_b,,d:s_d", pages[0], error, sizeof(error));
        ParsePage("Two|x:s_x:loop", pages[1], error, sizeof(error));
    }
    WheelEvent Step(const WheelInput& in) { return w.Step(in, pages, kMaxPages); }
};

void WheelRules() {
    {   // hold opens only while standing; released before that refuses
        Rig r;
        WheelInput in;
        in.keyHeld = true;
        in.still = false;
        CHECK(r.Step(in) == WheelEvent::None && !r.w.open && r.w.waiting);
        in.still = true;
        CHECK(r.Step(in) == WheelEvent::Opened && r.w.open);
        in.keyHeld = false;
        CHECK(r.Step(in) == WheelEvent::Closed && std::strcmp(r.w.why, "released with nothing selected") == 0);
    }
    {
        Rig r;
        WheelInput in;
        in.keyHeld = true;
        in.blocked = "enemy near";
        in.still = true;
        CHECK(r.Step(in) == WheelEvent::None);
        in.keyHeld = false;
        CHECK(r.Step(in) == WheelEvent::Refused && std::strcmp(r.w.why, "enemy near") == 0);
    }
    {   // the stick selects, keeps its slot when it springs back; release plays
        Rig r;
        WheelInput in;
        in.keyHeld = in.still = true;
        r.Step(in);
        in.stickValid = true;
        in.sx = 0.9f; in.sy = 0.9f;   // up right: slot 1, "b"
        CHECK(r.Step(in) == WheelEvent::None && r.w.selected == 1);
        in.sx = in.sy = 0.0f;
        CHECK(r.Step(in) == WheelEvent::None && r.w.selected == 1);
        in.keyHeld = false;
        CHECK(r.Step(in) == WheelEvent::Played && r.w.playPage == 0 && r.w.playSlot == 1 && !r.w.open);
        // still let go: nothing new opens
        CHECK(r.Step(in) == WheelEvent::None && !r.w.open);
    }
    {   // an empty slot selects nothing; the mouse in the middle selects nothing
        Rig r;
        WheelInput in;
        in.keyHeld = in.still = true;
        r.Step(in);
        in.mouseMoved = true;
        in.mx = 2.0f; in.my = 0.0f;   // right: slot 2 is empty
        r.Step(in);
        CHECK(r.w.selected == -1);
        in.mx = 0.0f; in.my = 3.0f;   // up: slot 0
        r.Step(in);
        CHECK(r.w.selected == 0);
        in.mx = 0.2f; in.my = 0.2f;   // back in the middle
        r.Step(in);
        CHECK(r.w.selected == -1);
        in.mx = 0.0f; in.my = -3.0f;  // down: slot 4 is not set
        r.Step(in);
        CHECK(r.w.selected == -1);
        in.mx = -3.0f; in.my = 3.0f;
        r.Step(in);
        CHECK(r.w.selected == -1);
        in.mx = 3.0f; in.my = 0.6f;   // slot 2 again, empty
        r.Step(in);
        in.mx = 0.0f; in.my = 3.0f;
        in.mouseMoved = false;
        r.Step(in);
        CHECK(r.w.selected == -1);    // no mouse movement, no change
    }
    {   // play at once with the left button or A
        Rig r;
        WheelInput in;
        in.keyHeld = in.still = true;
        r.Step(in);
        in.mouseMoved = true;
        in.mx = 0.0f; in.my = 3.0f;
        r.Step(in);
        in.playNow = true;
        CHECK(r.Step(in) == WheelEvent::Played && r.w.playSlot == 0 && std::strcmp(r.w.why, "picked") == 0);
    }
    {   // pages: LB/RB or Q/E switch and clear the selection; empty pages are skipped
        Rig r;
        WheelInput in;
        in.keyHeld = in.still = true;
        r.Step(in);
        in.stickValid = true;
        in.sy = 1.0f;
        r.Step(in);
        CHECK(r.w.selected == 0);
        in.stickValid = false;
        in.pageStep = 1;
        r.Step(in);
        CHECK(r.w.page == 1 && r.w.selected == -1 && r.w.pageSwitches == 1);
        r.Step(in);
        CHECK(r.w.page == 0);         // pages 3 and 4 are empty
        in.pageStep = -1;
        r.Step(in);
        CHECK(r.w.page == 1);
    }
    {   // moving, a block or a cancel close without playing
        Rig r;
        WheelInput in;
        in.keyHeld = in.still = true;
        r.Step(in);
        in.stickValid = true;
        in.sy = 1.0f;
        r.Step(in);
        in.moving = true;
        CHECK(r.Step(in) == WheelEvent::Closed && std::strcmp(r.w.why, "moved") == 0 && !r.w.open);
        // the key is still held: no reopening until it is pressed again
        in.moving = false;
        CHECK(r.Step(in) == WheelEvent::None && !r.w.open && !r.w.waiting);
        in.keyHeld = false;
        r.Step(in);
        in.keyHeld = true;
        CHECK(r.Step(in) == WheelEvent::Opened);
        in.cancel = true;
        CHECK(r.Step(in) == WheelEvent::Closed && std::strcmp(r.w.why, "cancelled") == 0);
        in.cancel = false;
        in.keyHeld = false;
        r.Step(in);
        in.keyHeld = true;
        r.Step(in);
        in.blocked = "a scene";
        CHECK(r.Step(in) == WheelEvent::Closed && std::strcmp(r.w.why, "a scene") == 0);
    }
    {   // a page without entries at the open: the first usable one is shown
        Rig r;
        r.w.page = 3;
        WheelInput in;
        in.keyHeld = in.still = true;
        CHECK(r.Step(in) == WheelEvent::Opened && r.w.page == 0);
    }
    {   // moving while waiting keeps it shut
        Rig r;
        WheelInput in;
        in.keyHeld = in.still = in.moving = true;
        CHECK(r.Step(in) == WheelEvent::None && !r.w.open);
        in.moving = false;
        CHECK(r.Step(in) == WheelEvent::Opened);
    }
}

void Ends() {
    RunInput r;
    r.id = 7;
    r.stateNow = 7;
    r.elapsedMs = 100;
    CHECK(Check(r) == End::None);
    r.stateNow = 9;
    CHECK(Check(r) == End::None);            // within the grace period
    r.elapsedMs = 300;
    CHECK(Check(r) == End::Overridden);
    r.stateNow = 7;
    r.animDone = true;
    CHECK(Check(r) == End::Finished);
    r.loop = true;
    CHECK(Check(r) == End::None);            // a loop never finishes by itself
    r.elapsedMs = 130000;
    CHECK(Check(r) == End::TimeLimit);
    r.loopLimitMs = 0;
    CHECK(Check(r) == End::None);
    r.moving = true;
    CHECK(Check(r) == End::Moved);
    r.damaged = true;
    CHECK(Check(r) == End::Damage);
    r.scene = true;
    CHECK(Check(r) == End::Scene);
    r.gone = true;
    CHECK(Check(r) == End::Gone);
    CHECK(ReplaysSavedState(End::Moved) && ReplaysSavedState(End::Finished) && ReplaysSavedState(End::Damage) && ReplaysSavedState(End::Enemy));
    CHECK(!ReplaysSavedState(End::Overridden) && !ReplaysSavedState(End::Scene) && !ReplaysSavedState(End::Gone) && !ReplaysSavedState(End::Replaced));
    CHECK(std::strcmp(EndName(End::Enemy), "enemy near") == 0 && std::strcmp(EndName(End::Count), "?") == 0);
}

void Bots() {
    BotView b;
    b.distance = 5.0f;
    b.idle = true;
    CHECK(BotMayJoin(b, 10.0f, 100, 99));
    CHECK(!BotMayJoin(b, 10.0f, 50, 50));
    CHECK(BotMayJoin(b, 10.0f, 50, 49));
    b.distance = 11.0f;
    CHECK(!BotMayJoin(b, 10.0f, 100, 0));
    b.distance = 5.0f;
    b.moving = true;
    CHECK(!BotMayJoin(b, 10.0f, 100, 0));
    b.moving = false;
    b.busy = true;
    CHECK(!BotMayJoin(b, 10.0f, 100, 0));
    b.busy = false;
    b.alive = false;
    CHECK(!BotMayJoin(b, 10.0f, 100, 0));
    CHECK(Roll(1) != Roll(2));
}

void Wire() {
    Packet p{};
    p.magic = kMagic;
    p.version = kVersion;
    p.kind = kStart;
    p.token = 0x1234;
    p.seq = 5;
    CHECK(Valid(p));
    unsigned char bytes[4];
    std::memcpy(bytes, &p.magic, 4);
    CHECK(bytes[0] == 'E' && bytes[1] == 'M' && bytes[2] == 'O' && bytes[3] == 'T');
    Packet bad = p;
    bad.actor = 4;
    CHECK(!Valid(bad));
    bad = p;
    bad.token = 0;
    CHECK(!Valid(bad));
    bad = p;
    bad.kind = 3;
    CHECK(!Valid(bad));
    Dedup d;
    CHECK(d.Fresh(p));
    CHECK(!d.Fresh(p));
    Packet stop = p;
    stop.kind = kStop;
    CHECK(!d.StopSeen(p));
    CHECK(d.Fresh(stop));
    CHECK(d.StopSeen(p));
    Packet other = p;
    other.actor = 1;
    CHECK(d.Fresh(other));
    for (uint32_t i = 0; i < 20; ++i) { Packet q = p; q.seq = 100 + i; d.Fresh(q); }
    CHECK(d.Fresh(p));   // forgotten after 16 newer ones
}
void Guards() {
    GuardSet g;
    CHECK(g.Find(0x100) == nullptr);
    CHECK(g.Add(0, 1) == nullptr);
    GuardSet::Slot* a = g.Add(0x100, 0xAAAA);
    CHECK(a && a->id == 0xAAAA && g.count == 1);
    a->held = 5;
    GuardSet::Slot* again = g.Add(0x100, 0xBBBB);   // same body, new emote: one slot, counters fresh
    CHECK(again == a && a->id == 0xBBBB && a->held == 0 && g.count == 1);
    CHECK(g.Add(0x200, 0xCCCC) && g.count == 2);
    CHECK(g.Find(0x200) && g.Find(0x200)->id == 0xCCCC);
    a->held = 7;
    const GuardSet::Slot gone = g.Remove(0x100);
    CHECK(gone.entity == 0x100 && gone.held == 7 && g.count == 1 && g.Find(0x100) == nullptr);
    CHECK(g.Remove(0x100).entity == 0 && g.count == 1);
    for (uint32_t i = 0; i < 20; ++i) g.Add(0x1000 + i, i);
    CHECK(g.count == GuardSet::kMax);
    CHECK(g.Find(0x1000 + 19) == nullptr);   // full: no slot, nothing overwritten
    CHECK(g.Find(0x200) != nullptr);
    g.Clear();
    CHECK(g.count == 0 && g.Find(0x200) == nullptr);
}
}  // namespace

int main() {
    Hash();
    Pages();
    Cycling();
    Sectors();
    Mouse();
    Standing();
    WheelRules();
    Ends();
    Bots();
    Wire();
    Guards();
    std::printf("coop_emotes_tests: %d checks, %d failed\n", checks, failures);
    std::printf(failures ? "FAILED\n" : "PASS\n");
    return failures ? 1 : 0;
}
