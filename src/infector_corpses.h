// Dead Space 2 United by Richard Hafer.
// Which dead bodies are human ones ("Infectors ignore player"): the part free of the game.
//
// An Infector infects human corpses, never the body of a dead Necromorph. The game does not say
// which is which in a way the plugin can read, so it is told by history: an NPC that was ever
// seen with health left is a Necromorph, and its body stays one; an NPC first found dead was
// placed dead by the level, a human body. Every look at the world goes through observe(), and
// endScan() forgets the entities that are gone, whose addresses the game may give to new ones.
#pragma once
#include <cstdint>
#include <iterator>
#include <unordered_set>

namespace ds2 {

enum class BodyKind { Alive, HumanCorpse, NecromorphCorpse };

class BodyTracker {
public:
    // A new level or a restart: nothing seen before is known any more.
    void reset() {
        seenAlive_.clear();
        present_.clear();
    }
    BodyKind observe(uint32_t entity, bool alive) {
        present_.insert(entity);
        if (alive) {
            seenAlive_.insert(entity);
            return BodyKind::Alive;
        }
        return seenAlive_.count(entity) ? BodyKind::NecromorphCorpse : BodyKind::HumanCorpse;
    }
    // After a whole look at the world: whatever was not met is freed and forgotten.
    void endScan() {
        for (auto it = seenAlive_.begin(); it != seenAlive_.end();)
            it = present_.count(*it) ? std::next(it) : seenAlive_.erase(it);
        present_.clear();
    }
    size_t known() const { return seenAlive_.size(); }

private:
    std::unordered_set<uint32_t> seenAlive_, present_;
};

}  // namespace ds2
