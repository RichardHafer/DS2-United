// Dead Space 2 United by Richard Hafer.
#pragma once
// When a necromorph's grab ends with its victim dead (runtime_coop_grapple.inc): pure logic.
// DeadSpaceNPCGrappleSM's postGrappleBranch goes to postGrapplePlayerDead, a state with no way
// out, unless the multiplayer bit is set. A single player game reloads after that death; ours
// goes on with a respawn, a partner or a downed rule, so the necro took the normal way out.
#include <cstdint>

namespace coop_grapple {

enum class Action : uint8_t { Original, NotDead };
enum class Why : uint8_t { Off, Multiplayer, NoTarget, DeathIsFinal, TargetAlive, TargetDead, Count };
inline const char* WhyName(Why w) {
    static const char* const kNames[] = {"switched off", "multiplayer bit", "no target", "a single player death", "target alive", "target dead"};
    return static_cast<unsigned>(w) < static_cast<unsigned>(Why::Count) ? kNames[static_cast<unsigned>(w)] : "?";
}
struct Verdict {
    Action action;
    Why why;
};
struct Situation {
    bool enabled = true;
    bool multiplayerBit = false;   // the game takes the normal way itself
    bool hasTarget = false;        // the grapple's target SafePtr
    bool targetDead = false;       // the target's IsDead (vtable +0x200), asked only when needed
    bool network = false, bots = false, respawnMap = false, survival = false;
};

// Whether a death here goes on without a level reload.
inline bool DeathGoesOn(const Situation& s) { return s.network || s.bots || s.respawnMap || s.survival; }

// Original: the game's own code decides. NotDead: the condition answers false, so the branch
// plays postGrappleAnim and leaves the grapple the way it does in multiplayer.
inline Verdict Decide(const Situation& s) {
    if (!s.enabled) return {Action::Original, Why::Off};
    if (s.multiplayerBit) return {Action::Original, Why::Multiplayer};
    if (!s.hasTarget) return {Action::Original, Why::NoTarget};
    if (!DeathGoesOn(s)) return {Action::Original, Why::DeathIsFinal};
    return {Action::NotDead, s.targetDead ? Why::TargetDead : Why::TargetAlive};
}

}  // namespace coop_grapple
