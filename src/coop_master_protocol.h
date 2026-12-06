// Dead Space 2 United by Richard Hafer.
#pragma once
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace coop_master {
struct Json {
    enum Type { Null, Boolean, Number, String, Array, Object } type = Null;
    bool boolean = false;
    int64_t number = 0;
    std::string string;
    std::vector<Json> array;
    std::map<std::string, Json> object;
    static Json Text(const std::string& s) { Json v; v.type = String; v.string = s; return v; }
    static Json Int(int64_t n) { Json v; v.type = Number; v.number = n; return v; }
    static Json Bool(bool b) { Json v; v.type = Boolean; v.boolean = b; return v; }
    static Json Obj() { Json v; v.type = Object; return v; }
    const Json* Find(const char* key) const { auto it = object.find(key); return type == Object && it != object.end() ? &it->second : nullptr; }
    bool TextAt(const char* key, std::string& out, size_t limit = 512) const {
        const auto* v = Find(key);
        if (!v || v->type != String || v->string.empty() || v->string.size() > limit) return false;
        for (unsigned char c : v->string) if (c < 32 || c >= 127) return false;
        out = v->string; return true;
    }
};

class Parser {
    const std::string& s;
    size_t at = 0, nodes = 0;
    void Space() { while (at < s.size() && (s[at] == ' ' || s[at] == '\r' || s[at] == '\n' || s[at] == '\t')) ++at; }
    bool Take(char c) { Space(); if (at >= s.size() || s[at] != c) return false; ++at; return true; }
    bool StringValue(std::string& out) {
        if (!Take('"')) return false;
        while (at < s.size()) {
            unsigned char c = static_cast<unsigned char>(s[at++]);
            if (c == '"') return true;
            if (c < 32 || c >= 127) return false;
            if (c == '\\') {
                if (at >= s.size()) return false;
                c = static_cast<unsigned char>(s[at++]);
                switch (c) {
                case '"': case '\\': case '/': break;
                case 'b': c = '\b'; break; case 'f': c = '\f'; break;
                case 'n': c = '\n'; break; case 'r': c = '\r'; break; case 't': c = '\t'; break;
                case 'u': {
                    unsigned value = 0;
                    for (int i = 0; i < 4; ++i) {
                        if (at >= s.size()) return false;
                        const char h = s[at++];
                        const int digit = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                        if (digit < 0) return false;
                        value = value * 16 + static_cast<unsigned>(digit);
                    }
                    // This API uses ASCII names and opaque ASCII identifiers.
                    if (value >= 127 || value == 0) return false;
                    c = static_cast<unsigned char>(value); break;
                }
                default: return false;
                }
            }
            if (!c || out.size() >= 8192) return false;
            out.push_back(static_cast<char>(c));
        }
        return false;
    }
    bool Value(Json& out, unsigned depth) {
        if (depth > 16 || ++nodes > 16384) return false;
        Space(); if (at >= s.size()) return false;
        const char c = s[at];
        if (c == '"') { out.type = Json::String; return StringValue(out.string); }
        if (c == '{' || c == '[') {
            ++at; out.type = c == '{' ? Json::Object : Json::Array;
            const char end = c == '{' ? '}' : ']';
            if (Take(end)) return true;
            do {
                std::string key;
                if (c == '{' && (!StringValue(key) || !Take(':') || out.object.count(key))) return false;
                Json value; if (!Value(value, depth + 1)) return false;
                if (c == '{') out.object.emplace(key, std::move(value)); else out.array.push_back(std::move(value));
                if (Take(end)) return true;
            } while (Take(','));
            return false;
        }
        for (const char* literal : {"null", "true", "false"}) {
            const std::string word(literal);
            if (s.compare(at, word.size(), word) == 0) {
                at += word.size(); out.type = word == "null" ? Json::Null : Json::Boolean; out.boolean = word == "true"; return true;
            }
        }
        const bool negative = c == '-'; if (negative) ++at;
        if (at >= s.size() || s[at] < '0' || s[at] > '9') return false;
        const size_t start = at;
        uint64_t n = 0;
        const uint64_t max = static_cast<uint64_t>(INT64_MAX);
        while (at < s.size() && s[at] >= '0' && s[at] <= '9') {
            const unsigned digit = s[at++] - '0';
            if (n > (max - digit) / 10) return false;
            n = n * 10 + digit;
        }
        if (at - start > 1 && s[start] == '0') return false;
        out.type = Json::Number; out.number = negative ? -static_cast<int64_t>(n) : static_cast<int64_t>(n); return true;
    }
public:
    explicit Parser(const std::string& input) : s(input) {}
    bool Parse(Json& out) { Json v; if (s.size() > 262144 || !Value(v, 0)) return false; Space(); if (at != s.size()) return false; out = std::move(v); return true; }
};

inline std::string Quote(const std::string& s) {
    std::string out = "\"";
    const char* hex = "0123456789abcdef";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c < 32 || c >= 127) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += static_cast<char>(c);
    }
    return out + '"';
}
inline std::string Serialize(const Json& v) {
    switch (v.type) {
    case Json::Null: return "null"; case Json::Boolean: return v.boolean ? "true" : "false";
    case Json::Number: return std::to_string(v.number); case Json::String: return Quote(v.string);
    case Json::Array: { std::string s = "["; for (const auto& x : v.array) { if (s.size() > 1) s += ','; s += Serialize(x); } return s + ']'; }
    case Json::Object: { std::string s = "{"; for (const auto& x : v.object) { if (s.size() > 1) s += ','; s += Quote(x.first) + ':' + Serialize(x.second); } return s + '}'; }
    }
    return "null";
}

enum class Operation { Create, Heartbeat, List, QuickPlay, Reserve, Challenge, Redeem, Abort, Cancel, Close,
    RelayProvision, RelayCredential, RelayClose, RelayBootstrap, RelayBootstrapList, RelayBootstrapClose };
inline const wchar_t* Route(Operation op) {
    switch (op) {
    case Operation::Create: return L"/v1/lobbies/create"; case Operation::Heartbeat: return L"/v1/lobbies/heartbeat";
    case Operation::List: return L"/v1/lobbies/list"; case Operation::QuickPlay: return L"/v1/quickplay";
    case Operation::Reserve: return L"/v1/admission/reserve"; case Operation::Redeem: return L"/v1/admission/redeem";
    case Operation::Challenge: return L"/v1/admission/challenge";
    case Operation::Abort: return L"/v1/admission/abort";
    case Operation::Cancel: return L"/v1/admission/cancel"; case Operation::Close: return L"/v1/lobbies/close";
    case Operation::RelayProvision: return L"/v1/relay/provision";
    case Operation::RelayCredential: return L"/v1/relay/credential";
    case Operation::RelayClose: return L"/v1/relay/close";
    case Operation::RelayBootstrap: return L"/v1/relay/bootstrap";
    case Operation::RelayBootstrapList: return L"/v1/relay/bootstrap-list";
    case Operation::RelayBootstrapClose: return L"/v1/relay/bootstrap-close";
    }
    return nullptr;
}
struct Compatibility {
    std::string protocol, build, content, rules;
    Json ToJson() const { auto v = Json::Obj(); v.object = {{"protocol", Json::Text(protocol)}, {"build", Json::Text(build)}, {"content", Json::Text(content)}, {"rules", Json::Text(rules)}}; return v; }
};
inline bool IntegerAt(const Json& v, const char* key, int64_t lo, int64_t hi) { const auto* p = v.Find(key); return p && p->type == Json::Number && p->number >= lo && p->number <= hi; }
inline bool ValidLobby(const Json& v) {
    std::string s;
    const auto* relay = v.Find("relay_required");
    if (relay && relay->type != Json::Boolean) return false;
    const auto* transport = v.Find("transport_verified");
    if (!transport || transport->type != Json::Boolean || transport->boolean) return false;
    if (!v.TextAt("id", s, 96) || !v.TextAt("name", s, 48) || !v.TextAt("map", s, 64) || !v.TextAt("region", s, 24) || !v.TextAt("phase", s, 16)) return false;
    if (s != "checking" && s != "waiting" && s != "loading" && s != "playing" && s != "results") return false;
    const auto* c = v.Find("compat");
    if (!c) return false;
    for (const char* key : {"protocol", "build", "content", "rules"}) if (!c->TextAt(key, s, 96)) return false;
    return IntegerAt(v, "capacity", 2, 8) && IntegerAt(v, "players", 1, 8) && IntegerAt(v, "bots", 0, 7) && IntegerAt(v, "available", 0, 7)
        && v.Find("players")->number + v.Find("bots")->number + v.Find("available")->number <= v.Find("capacity")->number;
}
inline bool IPv4(const std::string& ip, uint32_t& address) {
    address = 0;
    unsigned fields = 0, number = 0, digits = 0;
    for (char c : ip + '.') {
        if (c == '.') { if (!digits || digits > 3 || number > 255 || ++fields > 4) return false; address = (address << 8) | number; digits = number = 0; }
        else if (c >= '0' && c <= '9') { if (digits && !number) return false; number = number * 10 + c - '0'; ++digits; }
        else return false;
    }
    return fields == 4;
}
inline bool PrivateIPv4(const std::string& ip) {
    uint32_t address = 0;
    return IPv4(ip, address) && ((address >> 24) == 10 || (address >> 20) == 0xAC1 || (address >> 16) == 0xC0A8);
}
inline bool ValidEndpoint(const Json& v) {
    std::string ip; uint32_t address = 0;
    if (!v.TextAt("ip", ip, 15) || !IPv4(ip, address) || !address || address >= 0xE0000000) return false;
    return IntegerAt(v, "game_port", 1024, 63535) && IntegerAt(v, "data_port", 2024, 64535) && IntegerAt(v, "lobby_port", 3024, 65535)
        && v.Find("data_port")->number == v.Find("game_port")->number + 1000 && v.Find("lobby_port")->number == v.Find("game_port")->number + 2000;
}
inline bool ValidLanCandidate(const Json& value) {
    const auto* lan = value.Find("lan_endpoint");
    if (!lan) return true;
    const auto* endpoint = value.Find("endpoint"); std::string ip;
    return endpoint && ValidEndpoint(*endpoint) && ValidEndpoint(*lan) && lan->TextAt("ip", ip, 15) && PrivateIPv4(ip)
        && lan->Find("game_port")->number == endpoint->Find("game_port")->number;
}
inline bool HexId(const std::string& value, size_t length, bool nonzero = false) {
    if (value.size() != length) return false;
    bool any = false;
    for (char c : value) { if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false; any |= c != '0'; }
    return !nonzero || any;
}
inline bool RelaySecret(const std::string& secret) {
    const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    if (secret.size() != 43) return false;
    for (char c : secret) if (alphabet.find(c) == std::string::npos) return false;
    return (alphabet.find(secret.back()) & 3) == 0;
}
inline bool RelayStage(const Json& value) {
    std::string stage;
    return value.TextAt("stage", stage, 16) && (stage == "pending" || stage == "admitted_lobby") &&
        IntegerAt(value, "expires_in", 1, stage == "pending" ? 20 : 45);
}
inline bool RelayChannels(const Json* value, bool bootstrap, bool results) {
    if (!value || value->type != Json::Array) return false;
    const int first = bootstrap ? 3 : results ? 2 : 1;
    if (value->array.size() != static_cast<size_t>(4 - first)) return false;
    for (size_t i = 0; i < value->array.size(); ++i)
        if (value->array[i].type != Json::Number || value->array[i].number != first + static_cast<int>(i)) return false;
    return true;
}
inline bool ValidRelayResponse(const Json& value, bool bootstrap) {
    if (value.type != Json::Object || value.Find("error")) return false;
    std::string protocol, lobby, room, secret, ip, phase;
    if (!value.TextAt("protocol", protocol, 32) || protocol != (bootstrap ? "united-relay-bootstrap-1" : "united-relay-1") ||
        !value.TextAt("lobby", lobby, 96) || !value.TextAt("room", room, 32) || !HexId(room, 32) ||
        !value.TextAt("secret", secret, 43) || !RelaySecret(secret)) return false;
    const auto* endpoint = value.Find("endpoint"); uint32_t address = 0;
    if (!endpoint || !endpoint->TextAt("ip", ip, 15) || !IPv4(ip, address) || !address || address >= 0xE0000000 ||
        !IntegerAt(*endpoint, "port", 1024, 65535)) return false;
    const auto* members = value.Find("members");
    if (!members || members->type != Json::Array || members->array.size() < 2 || members->array.size() > 8 ||
        !IntegerAt(value, "peer", 0, static_cast<int64_t>(members->array.size()) - 1)) return false;
    for (size_t i = 0; i < members->array.size(); ++i)
        if (members->array[i].type != Json::Number || members->array[i].number != static_cast<int64_t>(i)) return false;
    if (bootstrap) {
        std::string reservation, kind, routeRoom, routeEndpoint;
        const auto* route = value.Find("route");
        return members->array.size() == 2 && value.TextAt("reservation", reservation, 96) && RelayStage(value) &&
            IntegerAt(value, "remote_peer", 0, 1) && value.Find("remote_peer")->number == 1 - value.Find("peer")->number &&
            RelayChannels(value.Find("channels"), true, false) && route && route->TextAt("kind", kind, 8) && kind == "relay" &&
            route->TextAt("room", routeRoom, 32) && routeRoom == room && IntegerAt(*route, "peer", 1, 1) &&
            route->TextAt("endpoint", routeEndpoint, 40) && routeEndpoint == "relay/" + room + "/1";
    }
    std::string match;
    if (!value.TextAt("match_id", match, 16) || !HexId(match, 16, true) || !value.TextAt("phase", phase, 16) ||
        (phase != "loading" && phase != "playing" && phase != "results") || !IntegerAt(value, "expires_in", 1, 45) ||
        !RelayChannels(value.Find("channels"), false, phase == "results")) return false;
    const auto* roster = value.Find("roster");
    if (!roster || roster->type != Json::Array || roster->array.size() != members->array.size()) return false;
    unsigned machines = 0, previous = 0;
    for (size_t i = 0; i < roster->array.size(); ++i) {
        const auto& row = roster->array[i];
        if (!IntegerAt(row, "peer", i, i) || !IntegerAt(row, "machine", 0, 7)) return false;
        const unsigned machine = static_cast<unsigned>(row.Find("machine")->number);
        if ((!i && machine) || (i && machine <= previous) || (machines & (1u << machine))) return false;
        previous = machine;
        machines |= 1u << machine;
    }
    return true;
}
// Recheck request identity before installing credentials from an asynchronous response.
inline bool BoundRelayResponse(const Json& value, const std::string& lobby, const std::string& match, unsigned machine) {
    if (machine > 7 || !ValidRelayResponse(value, false)) return false;
    return value.Find("lobby")->string == lobby && value.Find("match_id")->string == match &&
        value.Find("roster")->array[static_cast<size_t>(value.Find("peer")->number)].Find("machine")->number == machine;
}
inline bool BoundBootstrapResponse(const Json& value, const std::string& lobby, const std::string& reservation, unsigned peer) {
    return peer <= 1 && ValidRelayResponse(value, true) && value.Find("lobby")->string == lobby &&
        value.Find("reservation")->string == reservation && value.Find("peer")->number == peer;
}
inline bool ValidBootstrapList(const Json& value) {
    if (value.type != Json::Object || value.Find("error")) return false;
    const auto* list = value.Find("bootstraps");
    if (!list || list->type != Json::Array || list->array.size() > 7) return false;
    std::vector<std::string> reservations, rooms;
    for (const auto& entry : list->array) {
        std::string reservation, room;
        if (!entry.TextAt("reservation", reservation, 96) || !entry.TextAt("room", room, 32) || !HexId(room, 32) || !RelayStage(entry)) return false;
        for (const auto& old : reservations) if (old == reservation) return false;
        for (const auto& old : rooms) if (old == room) return false;
        reservations.push_back(reservation); rooms.push_back(room);
    }
    return true;
}
inline bool ValidResponse(Operation op, const Json& value) {
    if (value.type != Json::Object) return false;
    const auto* error = value.Find("error");
    if (error) return false;
    std::string s;
    const auto truth = [&value](const char* name) { const auto* p = value.Find(name); return p && p->type == Json::Boolean && p->boolean; };
    switch (op) {
    case Operation::List: { const auto* p = value.Find("lobbies"); if (!p || p->type != Json::Array || p->array.size() > 1024) return false; for (const auto& lobby : p->array) if (!ValidLobby(lobby)) return false; return true; }
    case Operation::Create: return value.Find("lobby") && ValidLobby(*value.Find("lobby")) && value.TextAt("join_code", s, 96) && IntegerAt(value, "heartbeat_seconds", 1, 30);
    case Operation::Heartbeat: return value.Find("lobby") && ValidLobby(*value.Find("lobby"));
    case Operation::QuickPlay: case Operation::Reserve: return value.TextAt("ticket", s, 512) && value.TextAt("proof_key", s, 64) && value.TextAt("reservation", s, 96) && value.Find("endpoint") && ValidEndpoint(*value.Find("endpoint")) && ValidLanCandidate(value) && value.Find("lobby") && ValidLobby(*value.Find("lobby")) && IntegerAt(value, "expires_in", 1, 30);
    case Operation::Challenge: return value.TextAt("challenge", s, 96) && value.TextAt("payload", s, 1024) && IntegerAt(value, "expires_in", 1, 30);
    case Operation::Redeem: return truth("admitted") && value.TextAt("client_id", s, 96) && IntegerAt(value, "seats", 1, 7);
    case Operation::Abort: return truth("aborted");
    case Operation::Cancel: return truth("cancelled"); case Operation::Close: return truth("closed");
    case Operation::RelayProvision: case Operation::RelayCredential: return ValidRelayResponse(value, false);
    case Operation::RelayBootstrap: return ValidRelayResponse(value, true);
    case Operation::RelayBootstrapList: return ValidBootstrapList(value);
    case Operation::RelayClose: case Operation::RelayBootstrapClose: return truth("closed");
    }
    return false;
}
} // namespace coop_master
