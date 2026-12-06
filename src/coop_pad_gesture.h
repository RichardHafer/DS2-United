// Dead Space 2 United by Richard Hafer.
// One pad button with three jobs: a tap, a double tap and a hold ([Shop] PadScheme=l3: L3 tap
// opens the supply terminal, a double tap calls the bots, a hold opens the debug menu).
// A press that ever overlaps the cancel button (R3: L3+R3 is the free camera) does nothing.
#pragma once
#include <cstdint>

namespace coop_pad_gesture {

enum class Event : uint8_t { None, Tap, DoubleTap, Hold };

struct Gesture {
    uint32_t tapWindowMs = 490;   // a second press this soon after the first release makes a double tap
    uint32_t holdMs = 500;        // held this long: a hold
    bool down = false, cancelled = false, holdFired = false, second = false, pendingTap = false;
    uint32_t pressAt = 0, releaseAt = 0;

    // Once per frame. A single tap is only known once the double tap window has passed.
    Event Update(bool button, bool cancel, uint32_t now) {
        Event out = Event::None;
        if (button && cancel) cancelled = true;
        if (button && !down) {
            down = true;
            pressAt = now;
            holdFired = false;
            if (cancel) cancelled = true;
            second = !cancelled && pendingTap && now - releaseAt <= tapWindowMs;
            pendingTap = false;
        } else if (button && down) {
            if (!cancelled && !second && !holdFired && now - pressAt >= holdMs) {
                holdFired = true;
                out = Event::Hold;
            }
        } else if (!button && down) {
            down = false;
            if (!cancelled && !holdFired) {
                if (second) out = Event::DoubleTap;
                else { pendingTap = true; releaseAt = now; }
            }
            second = false;
            if (!cancel) cancelled = false;
        } else if (!button) {
            if (cancelled && !cancel) cancelled = false;
            if (pendingTap && now - releaseAt > tapWindowMs) {
                pendingTap = false;
                out = Event::Tap;
            }
        }
        return out;
    }
};

}  // namespace coop_pad_gesture
