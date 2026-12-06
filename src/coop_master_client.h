// Dead Space 2 United by Richard Hafer.
#pragma once
#include "coop_master_protocol.h"
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace coop_master {
inline std::string Base64(const unsigned char* data, size_t count) {
    const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out; uint32_t bits = 0; unsigned held = 0;
    for (size_t i = 0; i < count; ++i) { bits = (bits << 8) | data[i]; held += 8; while (held >= 6) { held -= 6; out += alphabet[(bits >> held) & 63]; } }
    if (held) out += alphabet[(bits << (6 - held)) & 63]; return out;
}
inline bool Unbase64(const std::string& encoded, std::vector<unsigned char>& out) {
    if (encoded.empty() || encoded.size() > 2048) return false;
    const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    uint32_t bits = 0; unsigned held = 0; out.clear();
    for (char c : encoded) { const auto digit = alphabet.find(c); if (digit == std::string::npos) return false; bits = (bits << 6) | static_cast<uint32_t>(digit); held += 6; if (held >= 8) { held -= 8; out.push_back(static_cast<unsigned char>(bits >> held)); } }
    return Base64(out.data(), out.size()) == encoded;
}
// The caller must first bind the challenge's UDP source to its reserved host.
inline bool MakeProof(const std::string& key, const std::string& payload, const std::string& lobby,
                      const std::string& reservation, const std::string& challenge, const std::string& endpoint,
                      unsigned machine, std::string& proof, const std::string& relayRoom = "") {
    proof.clear();
    std::vector<unsigned char> secret, decoded;
    struct Wipe { std::vector<unsigned char>& bytes; ~Wipe() { if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size()); } } wipe{secret};
    if (payload.size() > 1024 || !Unbase64(key, secret) || secret.size() != 32 || !Unbase64(payload, decoded)) return false;
    Json claims; std::string value;
    if (!Parser(std::string(decoded.begin(), decoded.end())).Parse(claims) ||
        claims.object.size() != (relayRoom.empty() ? 5u : 7u) ||
        !claims.TextAt("lobby", value) || value != lobby || !claims.TextAt("reservation", value) || value != reservation ||
        !claims.TextAt("id", value) || value != challenge || !claims.TextAt("endpoint", value) || value != endpoint ||
        !IntegerAt(claims, "machine", 1, 7) || claims.Find("machine")->number != machine) return false;
    if (!relayRoom.empty() && (!HexId(relayRoom, 32) || endpoint != "relay/" + relayRoom + "/1" ||
        !claims.TextAt("relay_room", value, 32) || value != relayRoom || !IntegerAt(claims, "relay_peer", 1, 1))) return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr; BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32]{};
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) >= 0;
    if (ok) ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, secret.data(), static_cast<ULONG>(secret.size()), 0) >= 0;
    if (ok) ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(payload.data())), static_cast<ULONG>(payload.size()), 0) >= 0;
    if (ok) ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0;
    if (hash) BCryptDestroyHash(hash); if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    if (ok) proof = Base64(digest, sizeof(digest));
    SecureZeroMemory(digest, sizeof(digest)); return ok;
}
struct Result {
    uint32_t id = 0;
    uint64_t requestStartedAt = 0;
    Operation operation = Operation::List;
    unsigned status = 0;
    bool ok = false;
    std::string error;
    Json value;
};
struct Config {
    bool enabled = false;
    std::wstring url;
    static Config Read(const std::wstring& ini) {
        Config c;
        c.enabled = GetPrivateProfileIntW(L"MasterServer", L"Enabled", 0, ini.c_str()) != 0;
        wchar_t url[512]{};
        GetPrivateProfileStringW(L"MasterServer", L"Url", L"", url, 512, ini.c_str());
        c.url = url; return c;
    }
};
class Worker {
    struct Handle { HINTERNET value = nullptr; explicit Handle(HINTERNET p = nullptr) : value(p) {} ~Handle() { if (value) WinHttpCloseHandle(value); } };
    struct Request { uint32_t id; Operation operation; std::string body; ULONGLONG queued; };
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Request> requests;
    std::deque<Result> results;
    std::thread thread;
    bool stopping = false, started = false, secure = true;
    uint32_t nextId = 0;
    INTERNET_PORT port = 0;
    std::wstring hostname;
    std::string token;

    bool Send(const wchar_t* route, const std::string& body, bool authenticate, Result& result) {
        Handle session(WinHttpOpen(L"DS2United/1", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session.value) { result.error = "HTTP session unavailable"; return false; }
        WinHttpSetTimeouts(session.value, 2000, 2000, 2000, 2000);
        Handle connection(WinHttpConnect(session.value, hostname.c_str(), port, 0));
        Handle request(connection.value ? WinHttpOpenRequest(connection.value, L"POST", route, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0) : nullptr);
        if (!request.value) { result.error = "HTTP connection unavailable"; return false; }
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
        if (!WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) { result.error = "HTTP policy unavailable"; return false; }
        std::wstring headers = L"Content-Type: application/json\r\n";
        if (authenticate) headers += L"Authorization: Bearer " + std::wstring(token.begin(), token.end()) + L"\r\n";
        const ULONGLONG start = GetTickCount64();
        if (!WinHttpSendRequest(request.value, headers.c_str(), static_cast<DWORD>(headers.size()), const_cast<char*>(body.data()), static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) || !WinHttpReceiveResponse(request.value, nullptr)) {
            result.error = "HTTP request failed or timed out"; return false;
        }
        DWORD status = 0, bytes = sizeof(status);
        if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &bytes, WINHTTP_NO_HEADER_INDEX)) { result.error = "HTTP status missing"; return false; }
        result.status = status;
        std::string response;
        for (;;) {
            if (GetTickCount64() - start > 10000) { result.error = "HTTP response deadline"; return false; }
            char buffer[4096]; DWORD read = 0;
            if (!WinHttpReadData(request.value, buffer, sizeof(buffer), &read)) { result.error = "HTTP response failed"; return false; }
            if (!read) break;
            if (response.size() + read > 262144) { result.error = "HTTP response too large"; return false; }
            response.append(buffer, read);
        }
        if (!Parser(response).Parse(result.value)) { result.error = "Invalid service JSON"; return false; }
        if (status != 200) {
            if (!result.value.TextAt("error", result.error, 160)) result.error = "Service rejected request";
            if (status == 401) token.clear();
            return false;
        }
        return true;
    }
    void Run() {
        for (;;) {
            Request request;
            {
                std::unique_lock<std::mutex> guard(mutex);
                wake.wait(guard, [this] { return stopping || (!requests.empty() && results.size() < 32); });
                if (stopping) return;
                request = std::move(requests.front()); requests.pop_front();
            }
            Result result; result.id = request.id; result.operation = request.operation;
            if (GetTickCount64() - request.queued > 10000) {
                result.error = "Directory request expired in queue";
                std::lock_guard<std::mutex> guard(mutex); results.push_back(std::move(result)); continue;
            }
            if (token.empty()) {
                Result auth;
                if (!Send(L"/v1/session", "{}", false, auth) || !auth.value.TextAt("token", token, 128)) {
                    result.error = "Directory session failed"; result.status = auth.status;
                }
            }
            if (!token.empty()) {
                result.requestStartedAt = GetTickCount64();
                if (Send(Route(request.operation), request.body, true, result)) {
                    result.ok = ValidResponse(request.operation, result.value);
                    if (!result.ok) result.error = "Invalid service response schema";
                }
            }
            std::lock_guard<std::mutex> guard(mutex);
            results.push_back(std::move(result));
        }
    }
public:
    Worker() = default;
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;
    ~Worker() { Stop(); }
    bool Start(const Config& config) {
        std::lock_guard<std::mutex> guard(mutex);
        if (started || !config.enabled || config.url.size() > 511) return false;
        URL_COMPONENTS parts{}; parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = parts.dwUserNameLength = parts.dwPasswordLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(config.url.c_str(), 0, 0, &parts) || parts.dwUserNameLength || parts.dwPasswordLength || parts.dwExtraInfoLength || parts.dwUrlPathLength > 1 || !parts.dwHostNameLength) return false;
        hostname.assign(parts.lpszHostName, parts.dwHostNameLength); port = parts.nPort;
        secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
        if (!secure && !(parts.nScheme == INTERNET_SCHEME_HTTP && (hostname == L"127.0.0.1" || hostname == L"localhost" || hostname == L"::1"))) return false;
        stopping = false; started = true;
        thread = std::thread([this] { Run(); }); return true;
    }
    // Call before unloading the module, outside DllMain and game/render hooks.
    void Stop() {
        { std::lock_guard<std::mutex> guard(mutex); stopping = true; }
        wake.notify_all();
        if (thread.joinable()) thread.join();
        std::lock_guard<std::mutex> guard(mutex); started = false; requests.clear(); results.clear(); token.clear();
    }
    uint32_t Submit(Operation op, const Json& args) {
        if (!Route(op) || args.type != Json::Object) return 0;
        const auto body = Serialize(args);
        if (body.size() > 8192) return 0;
        std::lock_guard<std::mutex> guard(mutex);
        if (!started || stopping || requests.size() >= 32) return 0;
        if (!++nextId) ++nextId;
        requests.push_back({nextId, op, body, GetTickCount64()}); wake.notify_one(); return nextId;
    }
    bool Poll(Result& out) {
        std::lock_guard<std::mutex> guard(mutex);
        if (results.empty()) return false;
        out = std::move(results.front()); results.pop_front(); wake.notify_one(); return true;
    }
    uint32_t Create(const Json& args) { return Submit(Operation::Create, args); }
    uint32_t Heartbeat(const Json& args) { return Submit(Operation::Heartbeat, args); }
    uint32_t List(const Compatibility& compat, const std::string& cursor = "") { auto a = Json::Obj(); a.object["compat"] = compat.ToJson(); a.object["cursor"] = Json::Text(cursor); return Submit(Operation::List, a); }
    uint32_t QuickPlay(const Compatibility& compat, const std::string& region, unsigned seats = 1) { auto a = Json::Obj(); a.object = {{"compat", compat.ToJson()}, {"region", Json::Text(region)}, {"seats", Json::Int(seats)}}; return Submit(Operation::QuickPlay, a); }
    uint32_t Reserve(const Json& args) { return Submit(Operation::Reserve, args); }
    uint32_t Challenge(const std::string& lobby, const std::string& ticket, const std::string& endpoint, unsigned machine, const std::string& relayRoom = "") { auto a = Json::Obj(); a.object = {{"lobby", Json::Text(lobby)}, {"ticket", Json::Text(ticket)}, {"endpoint", Json::Text(endpoint)}, {"machine", Json::Int(machine)}}; if (!relayRoom.empty()) { a.object["relay_room"] = Json::Text(relayRoom); a.object["relay_peer"] = Json::Int(1); } return Submit(Operation::Challenge, a); }
    uint32_t Redeem(const Json& args) { return Submit(Operation::Redeem, args); }
    uint32_t Abort(const std::string& lobby, const std::string& ticket) { auto a = Json::Obj(); a.object = {{"lobby", Json::Text(lobby)}, {"ticket", Json::Text(ticket)}}; return Submit(Operation::Abort, a); }
    uint32_t Cancel(const std::string& reservation) { auto a = Json::Obj(); a.object["reservation"] = Json::Text(reservation); return Submit(Operation::Cancel, a); }
    uint32_t Close(const std::string& lobby) { auto a = Json::Obj(); a.object["lobby"] = Json::Text(lobby); return Submit(Operation::Close, a); }
    uint32_t RelayProvision(const Json& args) { return Submit(Operation::RelayProvision, args); }
    uint32_t RelayCredential(const std::string& lobby, const std::string& match) { auto a = Json::Obj(); a.object = {{"lobby", Json::Text(lobby)}, {"match_id", Json::Text(match)}}; return Submit(Operation::RelayCredential, a); }
    uint32_t RelayClose(const std::string& lobby, const std::string& match) { auto a = Json::Obj(); a.object = {{"lobby", Json::Text(lobby)}, {"match_id", Json::Text(match)}}; return Submit(Operation::RelayClose, a); }
    uint32_t RelayBootstrap(const std::string& lobby, const std::string& reservation) { auto a = Json::Obj(); a.object = {{"lobby", Json::Text(lobby)}, {"reservation", Json::Text(reservation)}}; return Submit(Operation::RelayBootstrap, a); }
    uint32_t RelayBootstrapList(const std::string& lobby) { auto a = Json::Obj(); a.object["lobby"] = Json::Text(lobby); return Submit(Operation::RelayBootstrapList, a); }
    uint32_t RelayBootstrapClose(const std::string& lobby, const std::string& reservation, const std::string& room, const std::string& match) { auto a = Json::Obj(); a.object = {{"lobby", Json::Text(lobby)}, {"reservation", Json::Text(reservation)}, {"room", Json::Text(room)}, {"match_id", Json::Text(match)}}; return Submit(Operation::RelayBootstrapClose, a); }
};
} // namespace coop_master
