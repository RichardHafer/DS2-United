// Dead Space 2 United by Richard Hafer.
// The emote wheel's picture (runtime_coop_emotes.inc fills it): a ring of eight slots in the
// panel's glass, frame and text colours, sized from the shorter screen side and [Shop] Scale,
// so it keeps its shape at any resolution and aspect. Drawn by the overlay's render hook;
// tests/coop_overlay_preview.cpp draws it on a real device without the game.
namespace overlay {
// The wheel's picture, handed to the render thread like the panel's View.
struct WheelView {
    int page = 0, pageCount = 0;
    char pageName[24] = "";
    char labels[coop_emotes::kSlots][24]{};
    uint8_t filled = 0, loops = 0, favorites = 0;
    int selected = -1;
    bool dirOn = false;
    float dirX = 0.0f, dirY = 0.0f;   // the pointer or stick, screen y down, length 0..1
    uint8_t padStyle = 0;
    char tabs[96] = "";
    char hint[192] = "";
    char center[40] = "";
};
SRWLOCK wheelLock = SRWLOCK_INIT;
WheelView wheelShared{}, wheelView{};
volatile LONG wheelVisible = 0, wheelFrames = 0, wheelShows = 0;
bool wheelNow = false;   // render thread
void PublishWheel(const WheelView& v) {
    AcquireSRWLockExclusive(&wheelLock);
    wheelShared = v;
    ReleaseSRWLockExclusive(&wheelLock);
    if (!InterlockedExchange(&wheelVisible, 1)) InterlockedIncrement(&wheelShows);
}
void HideWheel() { InterlockedExchange(&wheelVisible, 0); }
bool TakeEmoteWheel() {
    wheelNow = InterlockedCompareExchange(&wheelVisible, 0, 0) != 0;
    if (!wheelNow) return false;
    AcquireSRWLockShared(&wheelLock);
    wheelView = wheelShared;
    ReleaseSRWLockShared(&wheelLock);
    return true;
}
// A band of the ring between two angles (clockwise from the top), in `segs` steps.
void ArcBand(float cx, float cy, float r0, float r1, float a0, float a1, int segs, uint32_t color) {
    for (int i = 0; i < segs; ++i) {
        const float t0 = a0 + (a1 - a0) * i / segs, t1 = a0 + (a1 - a0) * (i + 1) / segs;
        const float s0 = std::sin(t0), c0 = -std::cos(t0), s1 = std::sin(t1), c1 = -std::cos(t1);
        Tri(cx + s0 * r1, cy + c0 * r1, cx + s1 * r1, cy + c1 * r1, cx + s0 * r0, cy + c0 * r0, color);
        Tri(cx + s1 * r1, cy + c1 * r1, cx + s1 * r0, cy + c1 * r0, cx + s0 * r0, cy + c0 * r0, color);
    }
}
void CenteredText(float cx, float y, const char* text, uint32_t color) { Text(static_cast<int>(cx) - TextWidth(text) / 2, static_cast<int>(y), text, color); }
void DrawEmoteWheel(int W, int H) {
    if (!wheelNow) return;
    const WheelView& v = wheelView;
    constexpr float kTau = 6.2831853f;
    constexpr int kSlots = coop_emotes::kSlots, kSegs = 10;
    const float px = static_cast<float>(font.px), lh = static_cast<float>(font.metrics.lineHeight);
    const float shortSide = static_cast<float>(W < H ? W : H);
    float scale = scalePercent / 100.0f;
    scale = scale < 0.5f ? 0.5f : scale > 2.0f ? 2.0f : scale;
    float R = shortSide * 0.27f * scale;
    if (R > shortSide * 0.40f) R = shortSide * 0.40f;
    if (R < px * 5.0f) R = px * 5.0f;
    const float r0 = R * 0.36f, cx = W * 0.5f, cy = H * 0.5f;
    const float t = px / 16.0f < 1.0f ? 1.0f : px / 16.0f, width = kTau / kSlots;
    glyphStyle = v.padStyle == 2 ? 2 : 1;
    // glass, a faint scan ring, the selected slot
    ArcBand(cx, cy, r0, R, 0.0f, kTau, kSlots * kSegs, kPanel);
    ArcBand(cx, cy, 0.0f, r0 - t, 0.0f, kTau, kSlots * kSegs, kPanel);
    for (float r = r0 + px * 0.5f; r < R; r += px * 0.5f) ArcBand(cx, cy, r, r + 1.0f, 0.0f, kTau, kSlots * 4, kScan);
    if (v.selected >= 0 && v.selected < kSlots) {
        const float a0 = (v.selected - 0.5f) * width, a1 = (v.selected + 0.5f) * width;
        ArcBand(cx, cy, r0, R, a0, a1, kSegs, kSelectBar);
        ArcBand(cx, cy, R, R + 3.0f * t, a0, a1, kSegs, kSelectMark);
    }
    // frame: outer and inner ring, the spokes between the slots
    ArcBand(cx, cy, R, R + t, 0.0f, kTau, kSlots * kSegs, kFrame);
    ArcBand(cx, cy, r0 - t, r0, 0.0f, kTau, kSlots * kSegs, kFrameDim);
    for (int s = 0; s < kSlots; ++s) {
        const float a = (s - 0.5f) * width;
        Stroke(cx + std::sin(a) * r0, cy - std::cos(a) * r0, cx + std::sin(a) * R, cy - std::cos(a) * R, t, kFrameDim);
    }
    // labels in the middle of their slots, cut to the room the slot has
    const float rm = (r0 + R) * 0.5f;
    const int room = static_cast<int>(std::min(R - r0, rm * width) * 0.92f);
    for (int s = 0; s < kSlots; ++s) {
        const float a = s * width, lx = cx + std::sin(a) * rm, ly = cy - std::cos(a) * rm;
        const bool on = (v.filled >> s) & 1;
        char cut[32];
        coop_shop::FitText(font.metrics, on ? v.labels[s] : "-", room, cut, sizeof(cut));
        const uint32_t color = !on ? kUnavailable : s == v.selected ? kTitle : kText;
        Text(static_cast<int>(lx) - TextWidth(cut) / 2, static_cast<int>(ly - lh * ((v.loops >> s) & 1 ? 0.8f : 0.5f)), cut, color);
        if (on && ((v.loops >> s) & 1)) CenteredText(lx, ly + lh * 0.05f, "LOOP", kTextDim);
        if (on && ((v.favorites >> s) & 1)) CenteredText(lx, ly - lh * ((v.loops >> s) & 1 ? 1.8f : 1.5f), "*", kPrice);
    }
    // the centre: the page and what letting go plays
    char cut[40];
    coop_shop::FitText(font.metrics, v.pageName, static_cast<int>(r0 * 1.7f), cut, sizeof(cut));
    CenteredText(cx, cy - lh * 1.05f, cut, kTitle);
    coop_shop::FitText(font.metrics, v.center, static_cast<int>(r0 * 1.8f), cut, sizeof(cut));
    CenteredText(cx, cy + lh * 0.05f, cut, v.selected >= 0 ? kPrice : kTextDim);
    if (v.dirOn) {
        const float d = r0 * 0.9f, s = px * 0.28f;
        const float x = cx + v.dirX * d, y = cy + v.dirY * d;
        Tri(x, y - s, x + s, y, x, y + s, kSelectMark);
        Tri(x, y - s, x, y + s, x - s, y, kSelectMark);
    }
    // the page row above, dots for the pages, the hint below
    const float top = cy - R - 3.0f * t - lh * 2.2f;
    CenteredText(cx, top, v.tabs, kTabText);
    if (v.pageCount > 1 && v.pageCount <= 12) {   // more pages: the PAGE i/N line says it
        const float gap = px * 0.7f, x0 = cx - gap * (v.pageCount - 1) * 0.5f, dy = top + lh * 1.5f;
        for (int i = 0; i < v.pageCount; ++i) Disc(x0 + gap * i, dy, px * (i == v.page ? 0.2f : 0.13f), i == v.page ? kSelectMark : kFrameDim);
    }
    const float bottom = cy + R + 3.0f * t + lh * 0.6f;
    const int hintW = TextWidth(v.hint) + static_cast<int>(px);
    Rect(static_cast<int>(cx) - hintW / 2, static_cast<int>(bottom - lh * 0.2f), hintW, static_cast<int>(lh * 1.4f), kPanel);
    CenteredText(cx, bottom, v.hint, kHint);
    InterlockedIncrement(&wheelFrames);
}
}  // namespace overlay
