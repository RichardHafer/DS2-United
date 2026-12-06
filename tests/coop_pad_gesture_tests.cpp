// Dead Space 2 United by Richard Hafer.
#include "../src/coop_pad_gesture.h"
#include <cassert>
#include <cstdio>

using coop_pad_gesture::Event;
using coop_pad_gesture::Gesture;

// Runs a timeline of (time, L3, R3) samples every 7 ms and counts the events.
struct Counts { int tap = 0, dbl = 0, hold = 0; };
Counts Run(Gesture& g, uint32_t from, uint32_t to, bool l3, bool r3, Counts c = {}) {
    for (uint32_t t = from; t < to; t += 7) {
        const Event e = g.Update(l3, r3, t);
        if (e == Event::Tap) ++c.tap;
        if (e == Event::DoubleTap) ++c.dbl;
        if (e == Event::Hold) ++c.hold;
    }
    return c;
}

int main() {
    {   // a tap opens the terminal once the double tap window passed
        Gesture g;
        Counts c = Run(g, 0, 100, true, false);
        c = Run(g, 100, 1200, false, false, c);
        assert(c.tap == 1 && c.dbl == 0 && c.hold == 0);
    }
    {   // two taps within the window: a double tap, no single tap
        Gesture g;
        Counts c = Run(g, 0, 100, true, false);
        c = Run(g, 100, 300, false, false, c);
        c = Run(g, 300, 400, true, false, c);
        c = Run(g, 400, 1500, false, false, c);
        assert(c.tap == 0 && c.dbl == 1 && c.hold == 0);
    }
    {   // two taps further apart: two single taps
        Gesture g;
        Counts c = Run(g, 0, 100, true, false);
        c = Run(g, 100, 800, false, false, c);
        c = Run(g, 800, 900, true, false, c);
        c = Run(g, 900, 2000, false, false, c);
        assert(c.tap == 2 && c.dbl == 0);
    }
    {   // held 500 ms: a hold, once, and no tap on release
        Gesture g;
        Counts c = Run(g, 0, 1500, true, false);
        c = Run(g, 1500, 3000, false, false, c);
        assert(c.hold == 1 && c.tap == 0 && c.dbl == 0);
    }
    {   // L3+R3 (free camera): nothing, whichever is pressed first or released first
        Gesture g;
        Counts c = Run(g, 0, 30, true, false);
        c = Run(g, 30, 900, true, true, c);
        c = Run(g, 900, 950, true, false, c);
        c = Run(g, 950, 2500, false, false, c);
        assert(c.tap == 0 && c.dbl == 0 && c.hold == 0);
        Gesture h;
        c = Run(h, 0, 40, false, true);
        c = Run(h, 40, 200, true, true, c);
        c = Run(h, 200, 260, false, true, c);
        c = Run(h, 260, 2000, false, false, c);
        assert(c.tap == 0 && c.dbl == 0 && c.hold == 0);
    }
    {   // a tap right before the free camera combo is dropped too
        Gesture g;
        Counts c = Run(g, 0, 100, true, false);
        c = Run(g, 100, 250, false, false, c);
        c = Run(g, 250, 600, true, true, c);
        c = Run(g, 600, 2000, false, false, c);
        assert(c.tap == 0 && c.dbl == 0 && c.hold == 0);
    }
    std::puts("coop_pad_gesture_tests: all passed");
    return 0;
}
