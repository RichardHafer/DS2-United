// Dead Space 2 United by Richard Hafer.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/coop_profile_store.h"
#include <cassert>
#include <thread>
#include <cstdio>

int main(int argc, char** argv) {
    using namespace coop_profile_store;
    if (argc == 2) {
        uint32_t xp = 0;
        return Award(argv[1], 0x1234567812345678ull, 250, xp) == AwardResult::AlreadyApplied && xp == 350 ? 0 : 1;
    }
    char folder[MAX_PATH]{};
    assert(GetTempPathA(MAX_PATH, folder));
    const std::string path = std::string(folder) + "united_profile_test_" + std::to_string(GetCurrentProcessId()) + ".ini";
    DeleteFileA(path.c_str());
    uint32_t xp = 77;
    assert(WriteValue(path, "Profile", "XP", "100"));
    assert(WriteValue(path, "WeaponKills", "plasma", "37"));
    assert(WriteValue(path, "UserSettings", "skin", "custom"));
    assert(Award(path, 0x1234567812345678ull, 250, xp) == AwardResult::Applied && xp == 350);
    {
        char exe[MAX_PATH]{};
        assert(GetModuleFileNameA(nullptr, exe, MAX_PATH));
        std::string command = std::string("\"") + exe + "\" \"" + path + "\"";
        STARTUPINFOA startup{}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        assert(CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process));
        assert(WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0);
        DWORD status = 1;
        assert(GetExitCodeProcess(process.hProcess, &status) && !status);
        CloseHandle(process.hThread); CloseHandle(process.hProcess);
    }
    xp = 0;
    assert(Award(path, 0x1234567812345678ull, 250, xp) == AwardResult::AlreadyApplied && xp == 350);
    assert(Award(path, 0x1234567812345678ull, 251, xp) == AwardResult::Conflict && xp == 350);
    assert(GetPrivateProfileIntA("WeaponKills", "plasma", 0, path.c_str()) == 37);
    char text[32]{};
    GetPrivateProfileStringA("UserSettings", "skin", "", text, sizeof(text), path.c_str());
    assert(std::string(text) == "custom");
    assert(Award(path, 0, 100, xp) == AwardResult::Applied && xp == 450);
    assert(Award(path, 0x1234567812345678ull, 250, xp) == AwardResult::AlreadyApplied && xp == 450);
    {
        Lock held(path);
        assert(held);
        AwardResult other = AwardResult::Applied;
        std::thread concurrent([&] { uint32_t untouched = 91; other = Award(path, 2, 1, untouched); assert(untouched == 91); });
        concurrent.join();
        assert(other == AwardResult::Failed);
    }
    // Sharing violation at replacement leaves the original and the caller intact.
    HANDLE open = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(open != INVALID_HANDLE_VALUE);
    assert(Award(path, 2, 99, xp) == AwardResult::Failed && xp == 450);
    CloseHandle(open);
    assert(GetPrivateProfileIntA("Profile", "XP", 0, path.c_str()) == 450);
    // An interrupted earlier transaction must never become the new baseline.
    assert(WriteValue(path + ".award.tmp", "Profile", "XP", "99999"));
    assert(Award(path, 2, 99, xp) == AwardResult::Applied && xp == 549);
    assert(WriteValue(path, "Profile", "XP", "4294967294"));
    assert(Award(path, 3, 100, xp) == AwardResult::Applied && xp == UINT32_MAX);
    assert(WriteValue(path, "Profile", "XP", "-1"));
    assert(Award(path, 4, 1, xp) == AwardResult::Failed && xp == UINT32_MAX);
    assert(DeleteFileA(path.c_str()));
    assert(Award(path, 5, 1, xp) == AwardResult::Applied && xp == 1);
    assert(DeleteFileA(path.c_str()));
    std::puts("profile store tests passed");
}
