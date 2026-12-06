// Dead Space 2 United by Richard Hafer.
#pragma once
// Pure rules of bot deaths in the campaign ([Bot] CampaignDeath, runtime_coop_bot.inc):
// which setting wins and the respawn clock. No game memory is touched here.
#include <cstdint>

namespace coop_bot_death {
constexpr int kRespawnMinS = 5, kRespawnMaxS = 300, kRespawnDefaultS = 20, kRespawnStepS = 5;
constexpr uint32_t kLieMs = 3000;              // the body lies this long before it is taken away
constexpr uint32_t kMaxStepMs = 500;           // one tick never counts more (a load, a clock jump)
constexpr uint32_t kMaxScenePauseMs = 180000;  // scenes hold the clock this long per death at most

inline int ClampRespawnS(int s) { return s < kRespawnMinS ? kRespawnMinS : s > kRespawnMaxS ? kRespawnMaxS : s; }
// The debug menu's choice (-1 = never used) wins over the INI for the rest of the session.
inline bool DeathOn(bool ini, int menu) { return menu >= 0 ? menu != 0 : ini; }
inline int RespawnS(int ini, int menu) { return ClampRespawnS(menu >= 0 ? menu : ini); }
inline int StepRespawnS(int s, int d) { return ClampRespawnS(s + d * kRespawnStepS); }

// Game time (the engine's sim clock, which stands still in the pause) from the death to the
// respawn. A scene holds it, up to kMaxScenePauseMs per death.
struct Clock {
    bool running = false;
    uint32_t totalMs = 0, leftMs = 0, sceneMs = 0, lastSim = 0;
    void Start(uint32_t ms, uint32_t sim) {
        *this = Clock{};
        running = true;
        totalMs = leftMs = ms;
        lastSim = sim;
    }
    void Stop() { *this = Clock{}; }
    // The game time this call counted.
    uint32_t Advance(uint32_t sim, bool scene) {
        if (!running) return 0;
        const int32_t delta = static_cast<int32_t>(sim - lastSim);
        lastSim = sim;
        uint32_t step = delta > 0 ? static_cast<uint32_t>(delta) : 0;
        if (step > kMaxStepMs) step = kMaxStepMs;
        if (scene && sceneMs < kMaxScenePauseMs) {
            sceneMs += step;
            return 0;
        }
        if (step > leftMs) step = leftMs;
        leftMs -= step;
        return step;
    }
    bool Done() const { return running && leftMs == 0; }
    uint32_t CountedMs() const { return totalMs - leftMs; }
    bool BodyMayGo() const { return running && (CountedMs() >= kLieMs || leftMs == 0); }
    bool SceneCapReached() const { return sceneMs >= kMaxScenePauseMs; }
};
}  // namespace coop_bot_death
