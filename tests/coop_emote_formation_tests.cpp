// Dead Space 2 United by Richard Hafer.
// Emote formations (spots apart, facing), favourites (toggle, pages in front, missing ids) and the
// wheel's file lines.
#include <cmath>
#include <cstdio>
#include <cstring>
#include "../src/coop_emote_formation.h"

using namespace coop_emote_formation;

namespace {
int failures = 0, checks = 0;
void Check(bool ok, const char* what, int line) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL line %d: %s\n", line, what); }
}
#define CHECK(x) Check((x), #x, __LINE__)

float Dist(const Spot& a, const Spot& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z)); }

void Formations() {
    for (unsigned s = 1; s < static_cast<unsigned>(Shape::Count); ++s) {
        for (int n = 1; n <= 7; ++n) {
            Spot spots[7];
            for (int k = 0; k < n; ++k) spots[k] = Place(static_cast<Shape>(s), k, n, 1.3f);
            for (int k = 0; k < n; ++k) {
                // nobody on the leader, nobody on another bot, every facing a unit vector
                CHECK(std::sqrt(spots[k].x * spots[k].x + spots[k].z * spots[k].z) >= 1.0f);
                CHECK(std::fabs(std::sqrt(spots[k].faceX * spots[k].faceX + spots[k].faceZ * spots[k].faceZ) - 1.0f) < 0.01f);
                for (int j = 0; j < k; ++j) CHECK(Dist(spots[j], spots[k]) >= 0.9f);
            }
        }
    }
    // the crew stands behind, the arc ahead and looks back at the leader
    CHECK(Place(Shape::Crew, 0, 3, 1.3f).z < 0.0f);
    CHECK(Place(Shape::Arc, 1, 3, 1.3f).z > 0.0f && Place(Shape::Arc, 1, 3, 1.3f).faceZ < -0.9f);
    CHECK(Place(Shape::FaceOff, 0, 1, 1.3f).faceZ < -0.9f);
    CHECK(FromName("face_off") == Shape::FaceOff && FromName("conga") == Shape::Conga && FromName("nonsense") == Shape::Crew);
    CHECK(Next(Shape::Free, -1) == Shape::FaceOff && Next(Shape::FaceOff, 1) == Shape::Free);
}

void Favs() {
    coop_emotes::Page base[3];
    char error[96];
    coop_emotes::ParsePage("One|A:state_a, B:state_b:loop, C:state_c", base[0], error, sizeof(error));
    coop_emotes::ParsePage("Two|D:state_d, E:state_e", base[1], error, sizeof(error));
    coop_emotes::ParsePage("", base[2], error, sizeof(error));
    Favorites f;
    CHECK(f.Toggle(coop_emotes::Sdbm("state_e")));
    CHECK(f.Toggle(coop_emotes::Sdbm("state_b")));
    CHECK(f.Toggle(coop_emotes::Sdbm("gone_from_ini")));
    coop_emotes::Page out[8];
    int favPages = -1;
    const int n = BuildPages(base, 2, f, out, 8, &favPages);
    CHECK(favPages == 1 && n == 3);
    CHECK(std::strcmp(out[0].name, "FAVORITES") == 0 && out[0].count == 2);
    CHECK(std::strcmp(out[0].entries[0].state, "state_e") == 0 && std::strcmp(out[0].entries[1].state, "state_b") == 0 && out[0].entries[1].loop);
    CHECK(std::strcmp(out[1].name, "One") == 0);
    CHECK(!f.Toggle(coop_emotes::Sdbm("state_e")) && f.count == 2 && !f.Has(coop_emotes::Sdbm("state_e")));
    // nine favourites make two pages
    Favorites many;
    coop_emotes::Page big;
    coop_emotes::ParsePage("Big|a:s1, b:s2, c:s3, d:s4, e:s5, f:s6, g:s7, h:s8", big, error, sizeof(error));
    coop_emotes::Page bases[2] = {big, base[0]};
    for (int s = 0; s < 8; ++s) many.Toggle(big.entries[s].id);
    many.Toggle(coop_emotes::Sdbm("state_a"));
    CHECK(BuildPages(bases, 2, many, out, 8, &favPages) == 4 && favPages == 2 && out[1].count == 1 && std::strcmp(out[1].name, "FAVORITES 2") == 0);
    // no favourites: the base pages as they are
    CHECK(BuildPages(base, 2, Favorites{}, out, 8, &favPages) == 2 && favPages == 0);
    // full list
    Favorites full;
    for (int i = 0; i < kMaxFavorites; ++i) full.Toggle(static_cast<uint32_t>(i + 1));
    bool wasFull = false;
    CHECK(!full.Toggle(999, &wasFull) && wasFull && full.count == kMaxFavorites);
}

void File() {
    WheelState w;
    ParseLine("# comment", w);
    ParseLine("formation = conga\r\n", w);
    ParseLine("bots=all", w);
    ParseLine("favorite=coop_emote_tailor_loop", w);
    ParseLine("favorite= pc_earpiece_listen ", w);
    ParseLine("garbage", w);
    CHECK(w.formation == Shape::Conga && w.botsAll == 1 && w.favoriteCount == 2);
    CHECK(std::strcmp(w.favorites[1], "pc_earpiece_listen") == 0);
}
}  // namespace

int main() {
    Formations();
    Favs();
    File();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
