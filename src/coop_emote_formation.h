// Dead Space 2 United by Richard Hafer.
// Emote wheel extras without game calls: the bots' dance formations (spots in the leader's frame)
// and the favourites (a list of state ids turned into wheel pages, kept in a small text file).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "coop_emotes.h"

namespace coop_emote_formation {

// --- formations ---
// Spots are in the leader's frame: x to his right, z ahead of him, in metres. `faceX/faceZ` is the
// direction the bot looks in that frame (0, 1 = the way the leader looks).
enum class Shape : uint8_t { Free, Crew, Line, Stage, Arc, Circle, Conga, Diamond, FaceOff, Count };
inline const char* Name(Shape s) {
    static const char* const kNames[] = {"FREE", "CREW", "LINE", "STAGE", "ARC", "CIRCLE", "CONGA", "DIAMOND", "FACE OFF"};
    const unsigned i = static_cast<unsigned>(s);
    return i < static_cast<unsigned>(Shape::Count) ? kNames[i] : "FREE";
}
inline Shape FromName(const char* text) {
    for (unsigned i = 0; i < static_cast<unsigned>(Shape::Count); ++i) {
        const char* n = Name(static_cast<Shape>(i));
        size_t k = 0;
        for (; n[k] && text[k]; ++k) {
            char a = text[k];
            if (a >= 'a' && a <= 'z') a = static_cast<char>(a - 32);
            if (a == '_') a = ' ';
            if (a != n[k]) break;
        }
        if (!n[k] && !text[k]) return static_cast<Shape>(i);
    }
    return Shape::Crew;
}
inline Shape Next(Shape s, int step) {
    const int count = static_cast<int>(Shape::Count);
    return static_cast<Shape>(((static_cast<int>(s) + step) % count + count) % count);
}
struct Spot { float x = 0.0f, z = 0.0f, faceX = 0.0f, faceZ = 1.0f; };
// The k-th of n bots (k from 0). Free gives the leader's own spot: the caller does not move them.
inline Spot Place(Shape s, int k, int n, float spacing) {
    Spot p;
    if (n < 1) n = 1;
    const float d = spacing;
    const int rank = k / 2 + 1;
    const float side = (k % 2 == 0) ? 1.0f : -1.0f;
    constexpr float kPi = 3.14159265f;
    switch (s) {
    case Shape::Crew:   // a V behind the leader, the lead in front
        p.x = side * rank * d * 0.9f;
        p.z = -rank * d * 0.9f;
        break;
    case Shape::Line:   // shoulder to shoulder
        p.x = side * rank * d;
        break;
    case Shape::Stage:  // backup dancers: one row behind, centred
        p.x = (k - (n - 1) * 0.5f) * d * 1.2f;
        p.z = -d * 1.6f;
        break;
    case Shape::Arc: {  // a half circle ahead, everybody watching the leader
        const float a = -kPi * 0.42f + kPi * 0.84f * (n == 1 ? 0.5f : static_cast<float>(k) / (n - 1));
        const float r = d * 2.0f;
        p.x = std::sin(a) * r;
        p.z = std::cos(a) * r;
        p.faceX = -std::sin(a);
        p.faceZ = -std::cos(a);
        break;
    }
    case Shape::Circle: {  // a ring around the leader, facing in
        const float a = kPi + 2.0f * kPi * (k + 0.5f) / n - kPi / n;
        const float r = d * 1.7f;
        p.x = std::sin(a) * r;
        p.z = std::cos(a) * r;
        p.faceX = -std::sin(a);
        p.faceZ = -std::cos(a);
        break;
    }
    case Shape::Conga:  // single file behind
        p.z = -(k + 1) * d;
        break;
    case Shape::Diamond:  // left, right, back, then rows behind
        if (k == 0) { p.x = -d; p.z = -d; }
        else if (k == 1) { p.x = d; p.z = -d; }
        else if (k == 2) { p.z = -2.0f * d; }
        else { p.x = side * d; p.z = -(2 + rank - 1) * d; }
        break;
    case Shape::FaceOff:  // a row ahead, facing the leader
        p.x = (k - (n - 1) * 0.5f) * d * 1.2f;
        p.z = d * 2.2f;
        p.faceZ = -1.0f;
        break;
    default:
        break;
    }
    return p;
}

// --- favourites ---
constexpr int kMaxFavorites = 32;
struct Favorites {
    uint32_t ids[kMaxFavorites]{};
    int count = 0;
    int Find(uint32_t id) const {
        for (int i = 0; i < count; ++i) if (ids[i] == id) return i;
        return -1;
    }
    bool Has(uint32_t id) const { return Find(id) >= 0; }
    // true: now a favourite; false: removed (or the list was full)
    bool Toggle(uint32_t id, bool* full = nullptr) {
        if (full) *full = false;
        const int at = Find(id);
        if (at >= 0) {
            for (int i = at; i + 1 < count; ++i) ids[i] = ids[i + 1];
            --count;
            return false;
        }
        if (count >= kMaxFavorites) { if (full) *full = true; return false; }
        ids[count++] = id;
        return true;
    }
};
// The first entry with this state id among the pages, or null.
inline const coop_emotes::Entry* FindEntry(const coop_emotes::Page* pages, int pageCount, uint32_t id) {
    for (int p = 0; p < pageCount; ++p)
        for (int s = 0; s < coop_emotes::kSlots; ++s)
            if (coop_emotes::Filled(pages[p].entries[s]) && pages[p].entries[s].id == id) return &pages[p].entries[s];
    return nullptr;
}
// Favourite pages (FAVORITES, FAVORITES 2, ...) in front of the base pages. Ids no base page has
// (the INI changed) are left out of the pages but stay in the list. Returns the number of pages
// in `out`; *favoritePages the ones in front.
inline int BuildPages(const coop_emotes::Page* basePages, int baseCount, const Favorites& fav, coop_emotes::Page* out, int outMax, int* favoritePages) {
    int n = 0, slot = 0;
    for (int i = 0; i < fav.count; ++i) {
        const coop_emotes::Entry* e = FindEntry(basePages, baseCount, fav.ids[i]);
        if (!e) continue;
        if (slot == 0) {
            if (n >= outMax) break;
            out[n] = coop_emotes::Page{};
            if (n == 0) std::snprintf(out[n].name, sizeof(out[n].name), "FAVORITES");
            else std::snprintf(out[n].name, sizeof(out[n].name), "FAVORITES %d", n + 1);
            ++n;
        }
        out[n - 1].entries[slot] = *e;
        out[n - 1].count = slot + 1;
        slot = (slot + 1) % coop_emotes::kSlots;
    }
    if (favoritePages) *favoritePages = n;
    for (int i = 0; i < baseCount && n < outMax; ++i) out[n++] = basePages[i];
    return n;
}

// --- the wheel's own file (plugins\DS2United_emotes\wheel.txt) ---
// "formation=CREW", "bots=all" or "bots=some", "favorite=<state name>", one per line, # comments.
struct WheelState {
    Shape formation = Shape::Crew;
    int botsAll = -1;   // -1 not in the file
    char favorites[kMaxFavorites][64]{};
    int favoriteCount = 0;
};
inline void ParseLine(const char* line, WheelState& out) {
    while (*line == ' ' || *line == '\t') ++line;
    if (!*line || *line == '#' || *line == ';') return;
    const char* eq = std::strchr(line, '=');
    if (!eq) return;
    char key[32] = "", value[64] = "";
    const size_t kl = static_cast<size_t>(eq - line) < sizeof(key) - 1 ? static_cast<size_t>(eq - line) : sizeof(key) - 1;
    std::memcpy(key, line, kl);
    while (kl && key[0] && (key[std::strlen(key) - 1] == ' ')) key[std::strlen(key) - 1] = 0;
    const char* v = eq + 1;
    while (*v == ' ') ++v;
    size_t vl = 0;
    while (v[vl] && v[vl] != '\r' && v[vl] != '\n' && vl < sizeof(value) - 1) { value[vl] = v[vl]; ++vl; }
    while (vl && value[vl - 1] == ' ') value[--vl] = 0;
    if (std::strcmp(key, "formation") == 0) out.formation = FromName(value);
    else if (std::strcmp(key, "bots") == 0) out.botsAll = std::strcmp(value, "all") == 0 ? 1 : 0;
    else if (std::strcmp(key, "favorite") == 0 && value[0] && out.favoriteCount < kMaxFavorites)
        std::snprintf(out.favorites[out.favoriteCount++], sizeof(out.favorites[0]), "%s", value);
}
}  // namespace coop_emote_formation
