// Dead Space 2 United by Richard Hafer.
// Group healing ([Coop] GroupHeal, off by default; rules in coop_groupheal.h).
//  * PowerUp::GiftHealth (0x00DCF480, thiscall(PowerUp*), plain ret, only caller UsePowerUp)
//    heals the owner with BonusHealth (attrs +0x334) * (1 + suit bonus, Uniform attrs +0x3CC).
//    Its ally part (ForEachAlliedRemotePlayerInRange 0x00B85EE0, MPLevelSettings radius +0x58
//    and coeff +0x5C, fallbacks 5.0 and 0.7) runs only with LevelManager +0x1C bit 1 (an MP
//    level) and only on PlayerManager players of the local team, and it sends the heal to the
//    ghost copies, where it never reaches the owner. So the plugin does that part.
//  * After the original: the user's own machine heals what it owns (its Isaac, the host its
//    bots) and sends a GHEL packet; every other machine heals what it owns in range of the user.
//  * Healing goes through HealthComponent::SetHealth (hits::CallSetHealth checks the slot), as
//    the heal field does: no damage message, so the damage gates and hit reports never see it.
namespace groupheal {
namespace gh = coop_groupheal;
constexpr uint32_t kGiftHealthRva = 0x9CF480;
constexpr uint32_t kPowerUpOwner = 0x240, kItemAttributes = 0x0C, kBonusHealth = 0x334;
constexpr uint32_t kWornUniform = 0x1688, kUniformAttributes = 0x0C, kSuitHealBonus = 0x3CC;
constexpr uint32_t kHealthFlags = 0xC4;
constexpr uint32_t kLevelManagerRva = 0x1C1C0A4, kLevelManagerFlags = 0x1C, kMpLevelSettingsRva = 0x1C21624;
constexpr unsigned kDetailLines = 60;

static_assert(sizeof(gh::Packet) != sizeof(coop_emotes::Packet) && sizeof(gh::Packet) != sizeof(coop_downed::StatePacket) &&
              sizeof(gh::Packet) != sizeof(coop_downed::RevivePacket) && sizeof(gh::Packet) != static_cast<size_t>(mesh::kPacketBytes),
              "the group heal packet shares a size with a packet that is handled before it");
constexpr bool SizeFree() {
    for (size_t s : kPacketSizes)
        if (s == sizeof(gh::Packet)) return false;
    return true;
}
static_assert(SizeFree(), "the group heal packet shares a size with another co-op packet");

gh::Config cfg;
bool installed = false;
safetyhook::InlineHook giftHook;
volatile LONG uses = 0, usesLocal = 0, usesBot = 0, usesForeign = 0, usesNoBonus = 0, usesNoPos = 0, nativeGateUses = 0;
volatile LONG healed = 0, healedCenti = 0, sent = 0, sendFailed = 0, received = 0, relayed = 0, rejected = 0, stale = 0, echoes = 0, ignoredOff = 0;
volatile LONG refusals[static_cast<int>(gh::Refuse::Count)]{};
volatile LONG detailLines = 0;
uint32_t seqOut = 0;
uint32_t lastSeq[16]{};   // by source machine; bot sources share the host's counter
bool seenSeq[16]{};
gh::Packet pending[4]{};
unsigned pendingCount = 0;

template<class... A> void Detail(const char* format, A... args) {
    if (InterlockedIncrement(&detailLines) <= static_cast<LONG>(kDetailLines)) gate::Event(format, args...);
}
int BotIndex(uint32_t entity) {
    if (!entity) return -1;
    for (unsigned i = 0; i < kMaxBots; ++i)
        if (botEntities[i] == entity) return static_cast<int>(i);
    return -1;
}
const char* Who(uint32_t entity, char* out, size_t size) {
    const int b = BotIndex(entity);
    if (b >= 0) std::snprintf(out, size, "bot %d (%s)", b + 1, bot::units[b].name);
    else if (entity && entity == LocalCampaignPlayer()) std::snprintf(out, size, "your Isaac %08X", entity);
    else std::snprintf(out, size, "%08X", entity);
    return out;
}
const char* SourceName(uint8_t source, char* out, size_t size) {
    if (source >= 0xF0 && source < 0xF0 + kMaxBots) std::snprintf(out, size, "host bot %u", source - 0xF0u + 1u);
    else std::snprintf(out, size, "machine %u", source);
    return out;
}

// One local body: decide, heal, log. Returns true when it got health.
bool HealOne(uint32_t entity, bool isSource, const float* from, float amount, float radius, const char* why) {
    gh::Target t;
    t.source = isSource;
    const uint32_t c = hits::FindHealthComponent(entity);
    uint8_t flags = 0;
    t.hasHealth = c && Read(c + hits::kHealthCurrent, &t.health, 4) && Read(c + hits::kHealthMax, &t.max, 4) && Read(c + kHealthFlags, &flags, 1);
    t.dead = t.hasHealth && gh::DeadByFlags(flags, t.health);
    t.downed = downed::Owns(entity);
    float at[3]{};
    t.hasPos = emotes::PosOf(entity, at) && gh::InRange(from, at, 1.0e6f, &t.distance);
    gh::Refuse r = gh::Decide(t, radius);
    char who[48];
    if (r == gh::Refuse::None) {
        const float target = gh::NewHealth(t.health, t.max, amount);
        float after = t.health;
        if (!hits::CallSetHealth(c, target) || !Read(c + hits::kHealthCurrent, &after, 4) || !(after > t.health)) r = gh::Refuse::SetHealthFailed;
        if (r == gh::Refuse::None) {
            InterlockedIncrement(&healed);
            InterlockedExchangeAdd(&healedCenti, static_cast<LONG>((after - t.health) * 100.0f + 0.5f));
            Detail("group heal (%s): %s %.1f -> %.1f of %.0f, %.1f m away", why, Who(entity, who, sizeof(who)), t.health, after, t.max, t.distance);
            return true;
        }
    }
    InterlockedIncrement(&refusals[static_cast<int>(r)]);
    if (r != gh::Refuse::Source && r != gh::Refuse::TooFar)
        Detail("group heal (%s): %s refused: %s (health %.1f of %.0f, %.1f m)", why, Who(entity, who, sizeof(who)), gh::RefuseName(r), t.health, t.max, t.distance);
    return false;
}
// Everything this machine owns: its Isaac, and on the host the bots.
unsigned HealOwned(uint32_t source, const float* from, float amount, float radius, const char* why) {
    unsigned n = 0;
    if (const uint32_t isaac = LocalCampaignPlayer()) n += HealOne(isaac, isaac == source, from, amount, radius, why) ? 1u : 0u;
    if (IsHost())
        for (unsigned i = 0; i < kMaxBots; ++i)
            if (botEntities[i]) n += HealOne(botEntities[i], botEntities[i] == source, from, amount, radius, why) ? 1u : 0u;
    return n;
}

bool NativeGate(bool& mpLevel, bool& mpSettings) {
    uint32_t lm = 0, mpls = 0;
    uint8_t flags = 0;
    mpLevel = Read(base + kLevelManagerRva, &lm, 4) && lm && Read(lm + kLevelManagerFlags, &flags, 1) && (flags & 2);
    mpSettings = Read(base + kMpLevelSettingsRva, &mpls, 4) && mpls;
    return mpLevel;
}

void OnUse(uint32_t powerUp) {
    uint32_t ownerRef = 0, attrs = 0;
    float bonus = 0.0f;
    if (!Read(powerUp + kPowerUpOwner, &ownerRef, 4) || !ownerRef || !Read(powerUp + kItemAttributes, &attrs, 4) || !attrs ||
        !Read(attrs + kBonusHealth, &bonus, 4) || !(bonus > 0.0f)) {
        InterlockedIncrement(&usesNoBonus);   // the stasis pack and other power-ups end here too
        return;
    }
    InterlockedIncrement(&uses);
    const uint32_t owner = ownerRef - 0x10;
    const uint32_t isaac = LocalCampaignPlayer();
    const int bot = IsHost() ? BotIndex(owner) : -1;
    char who[48];
    if (owner != isaac && bot < 0) {
        InterlockedIncrement(&usesForeign);
        Detail("group heal: med pack of %08X is not ours (not this machine's Isaac or a host bot), left alone", owner);
        return;
    }
    InterlockedIncrement(owner == isaac ? &usesLocal : &usesBot);
    uint32_t uniform = 0, uattrs = 0;
    float suit = 0.0f;
    if (!Read(owner + kWornUniform, &uniform, 4) || !uniform || !Read(uniform + kUniformAttributes, &uattrs, 4) || !uattrs || !Read(uattrs + kSuitHealBonus, &suit, 4))
        suit = 0.0f;
    const float amount = gh::AllyAmount(bonus, suit, cfg.share);
    float from[3]{};
    if (!emotes::PosOf(owner, from)) {
        InterlockedIncrement(&usesNoPos);
        Detail("group heal: %s used a med pack, but its position is unreadable", Who(owner, who, sizeof(who)));
        return;
    }
    bool mpLevel = false, mpSettings = false;
    if (NativeGate(mpLevel, mpSettings)) InterlockedIncrement(&nativeGateUses);
    Detail("group heal: %s used a med pack (bonus %.1f, suit +%.0f%%), allies within %.1f m get %.1f (share %.2f) at %.1f %.1f %.1f; native MP level bit %d, MPLevelSettings %d",
           Who(owner, who, sizeof(who)), bonus, suit * 100.0f, cfg.radius, amount, cfg.share, from[0], from[1], from[2], mpLevel ? 1 : 0, mpSettings ? 1 : 0);
    if (!(amount > 0.0f)) return;
    HealOwned(owner, from, amount, cfg.radius, owner == isaac ? "own med pack" : "bot's med pack");
    if (!network || !peerTable.Count() || !peerReadiness.token || pendingCount >= std::size(pending)) {
        if (network && peerTable.Count() && pendingCount >= std::size(pending)) InterlockedIncrement(&sendFailed);
        return;
    }
    gh::Packet& p = pending[pendingCount++];
    p = gh::Packet{};
    p.magic = gh::kMagic;
    p.version = gh::kVersion;
    p.source = bot >= 0 ? static_cast<uint8_t>(0xF0 + bot) : static_cast<uint8_t>(machineIndex & 0xFF);
    p.token = peerReadiness.token;
    p.seq = ++seqOut;
    std::memcpy(p.pos, from, sizeof(p.pos));
    p.amount = amount;
    p.radius = cfg.radius;
}

void __fastcall OnGiftHealth(void* powerUp, void*) {
    giftHook.thiscall<void>(powerUp);
    if (installed) OnUse(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(powerUp)));
}

// Sent from the Tick, where every other packet goes out.
void Tick(DWORD) {
    if (!installed || !pendingCount) return;
    for (unsigned i = 0; i < pendingCount; ++i)
        InterlockedIncrement(SendToPeers(&pending[i], sizeof(pending[i])) > 0 ? &sent : &sendFailed);
    pendingCount = 0;
}

bool OnBytes(const void* data, int size, unsigned slot, DWORD) {
    if (size != static_cast<int>(sizeof(gh::Packet))) return false;
    gh::Packet p{};
    std::memcpy(&p, data, sizeof(p));
    if (p.magic != gh::kMagic) return false;
    if (!gh::Valid(p) || !KnownPeerToken(p.token)) { InterlockedIncrement(&rejected); return true; }
    if (p.token == peerReadiness.token) { InterlockedIncrement(&echoes); return true; }
    InterlockedIncrement(&received);
    if (IsHost()) { RelayToOthers(data, size, slot); InterlockedIncrement(&relayed); }
    if (!installed) { InterlockedIncrement(&ignoredOff); return true; }
    const unsigned key = (p.source >= 0xF0 ? 0u : p.source) & 15u;
    if (seenSeq[key] && !gh::Newer(p.seq, lastSeq[key])) { InterlockedIncrement(&stale); return true; }
    seenSeq[key] = true;
    lastSeq[key] = p.seq;
    // The stricter of the two machines' radius settings decides.
    const float radius = p.radius < cfg.radius ? p.radius : cfg.radius;
    char src[32], why[48];
    SourceName(p.source, src, sizeof(src));
    std::snprintf(why, sizeof(why), "med pack of %s", src);
    const unsigned n = HealOwned(0, p.pos, p.amount, radius, why);
    Detail("group heal: %s used a med pack at %.1f %.1f %.1f (%.1f within %.1f m), %u body(ies) here healed", src, p.pos[0], p.pos[1], p.pos[2], p.amount, p.radius, n);
    return true;
}

void Install(FILE* log, const std::string& ini) {
    cfg.enabled = GetPrivateProfileIntA("Coop", "GroupHeal", 0, ini.c_str()) != 0;
    char text[32]{};
    GetPrivateProfileStringA("Coop", "GroupHealRadius", "5", text, sizeof(text), ini.c_str());
    cfg.radius = static_cast<float>(std::atof(text));
    GetPrivateProfileStringA("Coop", "GroupHealShare", "0.7", text, sizeof(text), ini.c_str());
    cfg.share = static_cast<float>(std::atof(text));
    cfg = gh::Sanitized(cfg);
    if (!cfg.enabled) { std::fprintf(log, "group heal off ([Coop] GroupHeal=0)\n"); return; }
    // push ebp / mov ebp,esp / and esp,-16 / sub esp,0C8h / push esi / mov esi,ecx / mov eax,[esi+240h]
    static const unsigned char kGift[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0x81, 0xEC, 0xC8, 0x00, 0x00, 0x00, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x40, 0x02, 0x00, 0x00};
    // the reads this module repeats: mov ecx,[esi+0Ch] ... movss xmm0,[ecx+334h]; the suit bonus mov ecx,[eax+1688h] / mov edx,[ecx+0Ch] / movss xmm1,[edx+3CCh]
    static const unsigned char kBonus[] = {0xF3, 0x0F, 0x10, 0x81, 0x34, 0x03, 0x00, 0x00};
    static const unsigned char kSuit[] = {0x8B, 0x88, 0x88, 0x16, 0x00, 0x00, 0x8B, 0x51, 0x0C, 0xF3, 0x0F, 0x10, 0x8A, 0xCC, 0x03, 0x00, 0x00};
    unsigned char bonusSeen[sizeof(kBonus)]{}, suitSeen[sizeof(kSuit)]{};
    const bool bonusOk = Read(base + kGiftHealthRva + 0x28, bonusSeen, sizeof(bonusSeen)) && std::memcmp(bonusSeen, kBonus, sizeof(kBonus)) == 0;
    const bool suitOk = Read(base + kGiftHealthRva + 0x9C, suitSeen, sizeof(suitSeen)) && std::memcmp(suitSeen, kSuit, sizeof(kSuit)) == 0;
    const bool setHealthOk = hits::kSetHealthRva == 0xB84C60;
    bool hooked = false;
    if (bonusOk && suitOk && setHealthOk)
        hooked = hook_site::Install(log, "group heal PowerUp::GiftHealth", base + kGiftHealthRva, kGift, sizeof(kGift), reinterpret_cast<void*>(OnGiftHealth), giftHook);
    installed = hooked;
    std::fprintf(log, "group heal %s: radius %.1f m, share %.2f of the user's full heal (MP defaults 5.0 / 0.70), field reads %s/%s, SetHealth %s, packet GHEL %u bytes\n",
                 installed ? "on" : "NOT installed", cfg.radius, cfg.share, bonusOk ? "ok" : "MISMATCH", suitOk ? "ok" : "MISMATCH", setHealthOk ? "ok" : "MISMATCH",
                 static_cast<unsigned>(sizeof(gh::Packet)));
}

void WriteDiagnostics(FILE* log) {
    if (!installed) return;
    const LONG sig = uses * 3 + healed * 5 + sent * 7 + received * 11 + rejected * 13 + stale * 17 + usesForeign * 19 + sendFailed * 23 + usesNoPos * 29;
    static LONG last = -1;
    if (sig == last) return;
    last = sig;
    std::fprintf(log, "group heal uses=%ld (yours %ld, bots %ld, not ours %ld, no position %ld, other power-ups %ld, native MP bit set %ld) healed=%ld (%.1f health) | refused:",
                 uses, usesLocal, usesBot, usesForeign, usesNoPos, usesNoBonus, nativeGateUses, healed, static_cast<float>(healedCenti) / 100.0f);
    for (int i = 1; i < static_cast<int>(gh::Refuse::Count); ++i)
        if (refusals[i]) std::fprintf(log, " [%s]=%ld", gh::RefuseName(static_cast<gh::Refuse>(i)), refusals[i]);
    std::fprintf(log, " | net sent=%ld failed=%ld received=%ld relayed=%ld stale=%ld rejected=%ld echoes=%ld ignored_off=%ld\n", sent, sendFailed, received, relayed, stale,
                 rejected, echoes, ignoredOff);
}
}  // namespace groupheal
