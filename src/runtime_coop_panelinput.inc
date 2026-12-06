// Dead Space 2 United by Richard Hafer.
// Keyboard and mouse for the overlay's panels, the supply terminal and the debug
// menu (10.10.: not everybody has a numpad). W/S the row, A/D the tab, Q/E a
// page (the debug menu: a chapter), Space uses the row. The mouse: moving it
// selects the row it points at, a click on a tab opens it, a click on the
// selected row uses it, a click on the arrows at the right scrolls. Read only
// while the game window has the focus; the game sees none of it while a panel
// is open (focusrate::PanelHolds).
// An XInput pad works too: the d-pad or the left stick the row and the tab, A uses the row,
// B closes, LB/RB a page. It is read through the game's own XInputGetState (focusrate::realPad),
// so the game, which sees an idle pad while a panel is open, never gets these presses.
namespace panelinput {
struct PadNow { uint16_t buttons = 0; bool up = false, down = false, left = false, right = false; };
int padUser = -1;
DWORD padSearchAt = 0;
volatile LONG padReads = 0;
PadNow ReadPad(bool focused) {
    PadNow out;
    if (!focused || !focusrate::realPad || camtools::PadTaken()) return out;
    struct State { DWORD packet; uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } s{};
    DWORD result = padUser >= 0 ? focusrate::realPad(static_cast<DWORD>(padUser), &s) : ERROR_DEVICE_NOT_CONNECTED;
    if (result != ERROR_SUCCESS && GetTickCount() - padSearchAt >= 1000) {
        padSearchAt = GetTickCount();
        padUser = -1;
        for (DWORD user = 0; user < 4 && padUser < 0; ++user)
            if ((result = focusrate::realPad(user, &s)) == ERROR_SUCCESS) padUser = static_cast<int>(user);
    }
    if (result != ERROR_SUCCESS) return out;
    InterlockedIncrement(&padReads);
    constexpr int kStick = 16000;
    out.buttons = s.buttons;
    out.up = (s.buttons & coop_camtools::kUp) || s.ly > kStick;
    out.down = (s.buttons & coop_camtools::kDown) || s.ly < -kStick;
    out.left = (s.buttons & coop_camtools::kLeft) || s.lx < -kStick;
    out.right = (s.buttons & coop_camtools::kRight) || s.lx > kStick;
    return out;
}
// What the hints show: the keys or the pad's buttons, whichever was used last (padMode), and
// the pad's family (padStyle 1 Xbox, 2 PlayStation). [Shop] PadGlyphs: auto, xbox, playstation.
volatile LONG padMode = 0, padStyle = 1, styleScans = 0;
int glyphSetting = 0;   // 0 auto, 1 xbox, 2 playstation
DWORD styleAt = 0;
void UsedPad() { InterlockedExchange(&padMode, 1); }
void UsedKeys() { InterlockedExchange(&padMode, 0); }
// A Sony pad among the HID devices (vendor 054C) means PlayStation glyphs, even when Steam Input
// shows it to the game as an Xbox pad; anything else gets Xbox ones.
void ScanStyle(DWORD now) {
    if (glyphSetting) { InterlockedExchange(&padStyle, glyphSetting); return; }
    if (styleAt && now - styleAt < 3000) return;
    styleAt = now ? now : 1;
    InterlockedIncrement(&styleScans);
    UINT count = 0;
    if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) != 0 || !count || count > 64) return;
    RAWINPUTDEVICELIST list[64];
    count = GetRawInputDeviceList(list, &count, sizeof(RAWINPUTDEVICELIST));
    if (count == static_cast<UINT>(-1)) return;
    LONG style = 1;
    for (UINT i = 0; i < count; ++i) {
        if (list[i].dwType != RIM_TYPEHID) continue;
        RID_DEVICE_INFO info{};
        info.cbSize = sizeof(info);
        UINT size = sizeof(info);
        if (GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICEINFO, &info, &size) == static_cast<UINT>(-1)) continue;
        // usage page 1, usage 4 joystick or 5 gamepad
        if (info.hid.dwVendorId == 0x054C && info.hid.usUsagePage == 1 && (info.hid.usUsage == 4 || info.hid.usUsage == 5)) style = 2;
    }
    InterlockedExchange(&padStyle, style);
}
// 0 when the hints show keys, else the pad family for the overlay's glyphs.
uint8_t HintStyle() { return InterlockedCompareExchange(&padMode, 0, 0) ? static_cast<uint8_t>(InterlockedCompareExchange(&padStyle, 0, 0)) : 0; }
// A pad binding as an edge per caller ("L3+R3"); with holdMs, held that long ("Back", 500).
// doubleTap: two short presses within 400 ms (a hold that opened something is none).
struct PadOpen {
    coop_camtools::PadBind bind;
    DWORD holdMs = 0, heldSince = 0, tapAt = 0;
    bool was = false, fired = false, doubleTap = false;
    bool Pressed(bool focused) {
        const bool held = bind.buttons && coop_camtools::Held(bind, ReadPad(focused).buttons);
        bool p = false;
        doubleTap = false;
        if (was && !held && !fired) {
            const DWORD now = GetTickCount();
            if (tapAt && now - tapAt <= 400) { doubleTap = true; tapAt = 0; UsedPad(); }
            else tapAt = now ? now : 1;
        }
        if (!holdMs) {
            p = held && !was;
        } else if (!held) {
            heldSince = 0;
            fired = false;
        } else {
            const DWORD now = GetTickCount();
            if (!heldSince) heldSince = now ? now : 1;
            if (!fired && now - heldSince >= holdMs) p = fired = true;
        }
        was = held;
        if (p) UsedPad();
        return p;
    }
};
// [Shop] PadScheme=l3: L3 tap the supply terminal, double tap the bots, hold the debug menu;
// L3+R3 (the free camera) does none of them. Shop and debug menu both tick it; the first
// call of a frame updates, events wait (at most 1 s) for the module that takes them.
bool l3Scheme = false;
coop_pad_gesture::Gesture l3;
DWORD l3UpdatedAt = 0, l3EventAt[4]{};
volatile LONG l3Taps = 0, l3Doubles = 0, l3Holds = 0, l3CameraSkips = 0;
void UpdateL3(bool focused) {
    if (!l3Scheme) return;
    const DWORD now = GetTickCount();
    if (l3UpdatedAt && now - l3UpdatedAt < 3) return;
    l3UpdatedAt = now;
    // The free camera and its playback fly with the sticks: a stick pushed hard clicks L3 by
    // accident, and that tap opened the supply terminal (30.11.). No L3 gesture while the camera
    // has the pad, nor for a second after it gave the pad back (the exit's L3+R3 release).
    static DWORD camPadAt = 0;
    if (camtools::PadTaken()) camPadAt = now ? now : 1;
    if (camPadAt && now - camPadAt < 1000) {
        l3 = coop_pad_gesture::Gesture{};
        for (DWORD& at : l3EventAt) at = 0;
        if (InterlockedIncrement(&l3CameraSkips) == 1) gate::Event("panel input: L3 gestures paused while the free camera has the pad (no supply terminal from a stick click)");
        return;
    }
    const uint16_t b = ReadPad(focused).buttons;
    const coop_pad_gesture::Event e = l3.Update((b & coop_camtools::kL3) != 0, (b & coop_camtools::kR3) != 0, now);
    if (e == coop_pad_gesture::Event::None) return;
    l3EventAt[static_cast<int>(e)] = now ? now : 1;
    InterlockedIncrement(e == coop_pad_gesture::Event::Tap ? &l3Taps : e == coop_pad_gesture::Event::DoubleTap ? &l3Doubles : &l3Holds);
    UsedPad();
}
bool TakeL3(coop_pad_gesture::Event e) {
    DWORD& at = l3EventAt[static_cast<int>(e)];
    const bool fresh = at && GetTickCount() - at < 1000;
    at = 0;
    return fresh;
}
struct Frame {
    bool up = false, down = false, left = false, right = false, pageUp = false, pageDown = false, use = false;
    int tab = -1;        // a tab clicked
    int hoverRow = -1;   // the row of the view the pointer moved onto
    int clickRow = -1;   // the row of the view clicked
    int scroll = 0;      // an arrow clicked: -1 up, +1 down
    bool close = false;  // B on the pad
};
volatile LONG clicks = 0, hovers = 0, pointerMisses = 0;

// The pointer in render target pixels: the cursor in the game window's client
// area, scaled to what the overlay draws on.
bool MousePos(int& x, int& y) {
    uint32_t window = 0;
    if (!Read(base + focusrate::kWindowRva, &window, 4) || !window) return false;
    const HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(window));
    POINT p{};
    RECT rc{};
    const LONG tw = InterlockedCompareExchange(&overlay::targetW, 0, 0), th = InterlockedCompareExchange(&overlay::targetH, 0, 0);
    if (!GetCursorPos(&p) || !ScreenToClient(hwnd, &p) || !GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0 || tw <= 0 || th <= 0) {
        InterlockedIncrement(&pointerMisses);
        return false;
    }
    x = static_cast<int>(static_cast<int64_t>(p.x) * tw / rc.right);
    y = static_cast<int>(static_cast<int64_t>(p.y) * th / rc.bottom);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= tw) x = tw - 1;
    if (y >= th) y = th - 1;
    return true;
}

struct Reader {
    coop_shop::Repeat rep[6];   // W S A D Q E
    coop_shop::Edge use, click, padUse, padClose;
    coop_shop::Repeat padRep[6];   // up down left right LB RB
    int lastX = -1, lastY = -1;
    uint16_t lastButtons = 0;
    bool lastStick = false;
    void Reset() { *this = Reader{}; }
    Frame Read(DWORD now, bool focused) {
        Frame f;
        auto down = [&](int vk) { return focused && (GetAsyncKeyState(vk) & 0x8000) != 0; };
        static const int kKeys[6] = {'W', 'S', 'A', 'D', 'Q', 'E'};
        bool step[6];
        for (int i = 0; i < 6; ++i) step[i] = rep[i].Step(down(kKeys[i]), now);
        f.up = step[0];
        f.down = step[1];
        f.left = step[2];
        f.right = step[3];
        f.pageUp = step[4];
        f.pageDown = step[5];
        f.use = use.Pressed(down(VK_SPACE));
        const PadNow pad = ReadPad(focused);
        const bool padStep[6] = {padRep[0].Step(pad.up, now), padRep[1].Step(pad.down, now), padRep[2].Step(pad.left, now), padRep[3].Step(pad.right, now),
                                 padRep[4].Step((pad.buttons & coop_camtools::kLb) != 0, now), padRep[5].Step((pad.buttons & coop_camtools::kRb) != 0, now)};
        // on the pad LB/RB switch the tabs and the d-pad's left/right do what Q/E do (pages, values)
        f.up = f.up || padStep[0];
        f.down = f.down || padStep[1];
        f.left = f.left || padStep[4];
        f.right = f.right || padStep[5];
        f.pageUp = f.pageUp || padStep[2];
        f.pageDown = f.pageDown || padStep[3];
        f.use = padUse.Pressed((pad.buttons & coop_camtools::kA) != 0) || f.use;
        f.close = padClose.Pressed((pad.buttons & coop_camtools::kB) != 0);
        const bool stick = pad.up || pad.down || pad.left || pad.right;
        if ((pad.buttons & ~lastButtons) || (stick && !lastStick)) UsedPad();
        lastButtons = pad.buttons;
        lastStick = stick;
        bool keys = down(VK_SPACE) || down(VK_ESCAPE);
        for (int i = 0; i < 6; ++i) keys = keys || down(kKeys[i]);
        const bool pressed = click.Pressed(down(VK_LBUTTON));
        if (keys || pressed) UsedKeys();
        ScanStyle(now);
        int x = 0, y = 0;
        if (!focused || !MousePos(x, y)) { overlay::SetPointer(false, 0, 0); return f; }
        overlay::SetPointer(true, x, y);
        const bool moved = lastX >= 0 && (x != lastX || y != lastY);
        if (moved && (std::abs(x - lastX) + std::abs(y - lastY)) > 6) UsedKeys();
        lastX = x;
        lastY = y;
        const overlay::HitMap m = overlay::Hits();
        if (!m.valid) return f;
        const bool inRows = x >= m.rowsX0 && x < m.rowsX1 && y >= m.rowsY0 && y < m.rowsY0 + m.rowsShown * m.rowLine;
        const int k = inRows ? (y - m.rowsY0) / m.rowLine : -1;
        if (pressed) {
            InterlockedIncrement(&clicks);
            for (int i = 0; i < m.tabCount; ++i)
                if (x >= m.tabX0[i] && x < m.tabX1[i] && y >= m.tabY0 && y < m.tabY1) f.tab = i;
            if (inRows && x >= m.arrowX0 && (k == 0 || k == m.rowsShown - 1)) f.scroll = k == 0 ? -1 : 1;
            else if (inRows) f.clickRow = m.rowFirst + k;
        } else if (moved && inRows && x < m.arrowX0) {
            f.hoverRow = m.rowFirst + k;
            InterlockedIncrement(&hovers);
        }
        return f;
    }
};
}  // namespace panelinput
