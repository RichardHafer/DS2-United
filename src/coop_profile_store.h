// Dead Space 2 United by Richard Hafer.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <string>

namespace coop_profile_store {
enum class AwardResult { Applied, AlreadyApplied, Failed, Conflict };

// Every writer to the profile uses this recursive, non-waiting process lock.
class Lock {
    HANDLE mutex_ = nullptr;
    bool held_ = false;
public:
    explicit Lock(const std::string& path) {
        char full[32768]{};
        const DWORD length = GetFullPathNameA(path.c_str(), sizeof(full), full, nullptr);
        if (!length || length >= sizeof(full)) return;
        uint64_t hash = 14695981039346656037ull;
        for (DWORD i = 0; i < length; ++i) {
            unsigned char c = static_cast<unsigned char>(full[i]);
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            hash = (hash ^ c) * 1099511628211ull;
        }
        char name[80];
        std::snprintf(name, sizeof(name), "Local\\DS2UnitedProfile_%016llX", hash);
        mutex_ = CreateMutexA(nullptr, FALSE, name);
        if (mutex_) {
            const DWORD result = WaitForSingleObject(mutex_, 0);
            held_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
        }
    }
    ~Lock() { if (held_) ReleaseMutex(mutex_); if (mutex_) CloseHandle(mutex_); }
    explicit operator bool() const { return held_; }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
};

inline bool ReadNumber(const std::string& path, const char* key, uint64_t& value, unsigned radix = 10) {
    char text[32]{};
    const DWORD n = GetPrivateProfileStringA("Profile", key, "0", text, sizeof(text), path.c_str());
    if (!n || n >= sizeof(text) - 1) return false;
    value = 0;
    for (DWORD i = 0; i < n; ++i) {
        const char c = text[i];
        const unsigned digit = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 255;
        if (digit >= radix || value > (UINT64_MAX - digit) / radix) return false;
        value = value * radix + digit;
    }
    return true;
}

inline bool WriteValue(const std::string& path, const char* section, const char* key, const char* value) {
    Lock lock(path);
    return lock && WritePrivateProfileStringA(section, key, value, path.c_str());
}

// XP and its replay marker enter the profile through one same-directory rename.
// The marker covers the last committed match; it is not a match history service.
inline AwardResult Award(const std::string& path, uint64_t match, uint32_t earned, uint32_t& newXp) {
    if (path.empty()) return AwardResult::Failed;
    Lock lock(path);
    if (!lock) return AwardResult::Failed;
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, path.c_str());
    uint64_t xp = 0, last = 0, amount = 0;
    if (!ReadNumber(path, "XP", xp) || xp > UINT32_MAX ||
        !ReadNumber(path, "LastMatch", last, 16) ||
        !ReadNumber(path, "LastMatchXP", amount) || amount > UINT32_MAX) return AwardResult::Failed;
    if (match && last == match) {
        if (amount != earned) return AwardResult::Conflict;
        newXp = static_cast<uint32_t>(xp);
        return AwardResult::AlreadyApplied;
    }
    const uint64_t sum = xp + earned;
    const uint32_t next = sum > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(sum);
    const std::string temp = path + ".award.tmp";
    const DWORD attributes = GetFileAttributesA(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) || !CopyFileA(path.c_str(), temp.c_str(), FALSE)) return AwardResult::Failed;
    } else {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return AwardResult::Failed;
        HANDLE file = CreateFileA(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return AwardResult::Failed;
        CloseHandle(file);
    }
    char value[32];
    std::snprintf(value, sizeof(value), "%u", next);
    bool ok = WritePrivateProfileStringA("Profile", "XP", value, temp.c_str()) != FALSE;
    if (match) {
        std::snprintf(value, sizeof(value), "%016llX", match);
        ok = ok && WritePrivateProfileStringA("Profile", "LastMatch", value, temp.c_str());
        std::snprintf(value, sizeof(value), "%u", earned);
        ok = ok && WritePrivateProfileStringA("Profile", "LastMatchXP", value, temp.c_str());
    }
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, temp.c_str());
    HANDLE file = CreateFileA(temp.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) ok = false;
    else { if (!FlushFileBuffers(file)) ok = false; CloseHandle(file); }
    if (ok) ok = MoveFileExA(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) { DeleteFileA(temp.c_str()); return AwardResult::Failed; }
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, path.c_str());
    newXp = next;
    return AwardResult::Applied;
}
} // namespace coop_profile_store
