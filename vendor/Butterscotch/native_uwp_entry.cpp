/*
 * SDL3's WinRT bootstrap must live in a C++/CX translation unit.  Keep this
 * file intentionally tiny, just like SDL's own UWP test entry point; the
 * actual Butterscotch setup lives in native_uwp_main.cpp and is not compiled
 * with /ZW.
 */
#include <SDL3/SDL_main.h>

#include <windows.h>
#include <cstring>
#include <cwchar>
#include <string>
#include "native_uwp_gamepad.h"

#include <ppltasks.h>
using namespace Windows::ApplicationModel;
using namespace Windows::Storage;
using namespace Windows::Gaming::Input;

static void appendEntryLog(const char *message);

extern "C" bool native_uwp_is_input_qa(void)
{
#ifdef BUTTERSCOTCH_REVAMPED_COMPAT
    try { return std::wcscmp(Package::Current->Id->Name->Data(), L"ReVamped.Butterscotch.InputQA") == 0; }
    catch (...) { return false; }
#else
    return false;
#endif
}

// Poll the UWP API directly; some Xbox UWP devices are not exposed by SDL's
// RawGameController enumeration even though Gamepad is available.
extern "C" int native_uwp_poll_gamepads(NativeUwpGamepadReading *readings, int capacity)
{
    static bool reportedFailure = false;
    try {
        auto gamepads = Gamepad::Gamepads;
        int count = static_cast<int>(gamepads->Size);
        if (count > capacity) count = capacity;
        for (int i = 0; i < count; ++i) {
            auto r = gamepads->GetAt(static_cast<unsigned>(i))->GetCurrentReading();
            uint64_t b = static_cast<uint64_t>(r.Buttons);
            readings[i] = {};
            const GamepadButtons mapping[] = {
                GamepadButtons::A, GamepadButtons::B, GamepadButtons::X, GamepadButtons::Y,
                GamepadButtons::LeftShoulder, GamepadButtons::RightShoulder,
                GamepadButtons::None, GamepadButtons::None,
                GamepadButtons::View, GamepadButtons::Menu,
                GamepadButtons::LeftThumbstick, GamepadButtons::RightThumbstick,
                GamepadButtons::DPadUp, GamepadButtons::DPadDown,
                GamepadButtons::DPadLeft, GamepadButtons::DPadRight
            };
            for (unsigned j = 0; j < sizeof(mapping)/sizeof(mapping[0]); ++j) {
                if (b & static_cast<uint64_t>(mapping[j])) readings[i].buttons |= (1u << j);
            }
            readings[i].left_x = static_cast<float>(r.LeftThumbstickX);
            readings[i].left_y = static_cast<float>(-r.LeftThumbstickY);
            readings[i].right_x = static_cast<float>(r.RightThumbstickX);
            readings[i].right_y = static_cast<float>(-r.RightThumbstickY);
            readings[i].left_trigger = static_cast<float>(r.LeftTrigger);
            readings[i].right_trigger = static_cast<float>(r.RightTrigger);
        }
        return count;
    } catch (Platform::Exception^) {
        if (!reportedFailure) { appendEntryLog("UWP direct Gamepad API failed; using SDL fallback"); reportedFailure = true; }
        return 0;
    }
}

extern "C" int native_uwp_set_gamepad_vibration(int index, float left, float right)
{
    try {
        auto gamepads = Gamepad::Gamepads;
        if (index < 0 || static_cast<unsigned>(index) >= gamepads->Size) return 0;
        GamepadVibration vibration = {};
        vibration.LeftMotor = left;
        vibration.RightMotor = right;
        gamepads->GetAt(static_cast<unsigned>(index))->Vibration = vibration;
        return 1;
    } catch (Platform::Exception^) {
        return 0;
    }
}

// Only the separately registered QA container can synthesize a pickup. The
// player's installed development/release identities always return false.
extern "C" bool native_uwp_is_text_qa(void)
{
#ifdef BUTTERSCOTCH_REVAMPED_COMPAT
    try { return std::wcscmp(Package::Current->Id->Name->Data(), L"ReVamped.Butterscotch.TextQA") == 0; }
    catch (...) { return false; }
#else
    return false;
#endif
}

// Development registration can reuse an installed container without copying
// hundreds of MB for every executable-only test. Release packages ignore this.
extern "C" const char *native_uwp_development_data_path(void)
{
    static std::string path;
    try {
        if (!Package::Current->IsDevelopmentMode) return nullptr;
        std::wstring config = Package::Current->InstalledLocation->Path->Data();
        config += L"\\development-data-path.txt";
        HANDLE file = CreateFile2(config.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                  OPEN_EXISTING, nullptr);
        if (file == INVALID_HANDLE_VALUE) return nullptr;
        char buffer[4096];
        DWORD count = 0;
        BOOL ok = ReadFile(file, buffer, sizeof(buffer) - 1, &count, nullptr);
        CloseHandle(file);
        if (!ok || count == 0 || count >= sizeof(buffer) - 1) return nullptr;
        path.assign(buffer, count);
        while (!path.empty() && (path.back() == '\r' || path.back() == '\n')) path.pop_back();
        return path.empty() ? nullptr : path.c_str();
    } catch (...) {
        return nullptr;
    }
}

extern "C" const char *native_uwp_installed_path(void)
{
    static std::wstring widePath;
    static std::string path;
    try {
        widePath = Package::Current->InstalledLocation->Path->Data();
        const int required = WideCharToMultiByte(CP_UTF8, 0, widePath.c_str(), -1,
                                                  nullptr, 0, nullptr, nullptr);
        if (required <= 1) {
            appendEntryLog("package path conversion returned no characters");
            return nullptr;
        }
        path.resize(static_cast<size_t>(required));
        WideCharToMultiByte(CP_UTF8, 0, widePath.c_str(), -1,
                            &path[0], required, nullptr, nullptr);
        path.resize(static_cast<size_t>(required - 1));
        if (path.empty() || path.back() != '\\') {
            path += '\\';
        }
        appendEntryLog("package installed path resolved");
        return path.c_str();
    } catch (...) {
        appendEntryLog("package installed path threw an exception");
        OutputDebugStringA("Metroid Prime Origins: failed to get the package installed path.\n");
        return nullptr;
    }
}

extern "C" const char *native_uwp_local_path(void)
{
    static std::wstring widePath;
    static std::string path;
    try {
        widePath = ApplicationData::Current->LocalFolder->Path->Data();
        const int required = WideCharToMultiByte(CP_UTF8, 0, widePath.c_str(), -1,
                                                  nullptr, 0, nullptr, nullptr);
        if (required <= 1) {
            appendEntryLog("local path conversion returned no characters");
            return nullptr;
        }
        path.resize(static_cast<size_t>(required));
        WideCharToMultiByte(CP_UTF8, 0, widePath.c_str(), -1,
                            &path[0], required, nullptr, nullptr);
        path.resize(static_cast<size_t>(required - 1));
        if (path.empty() || path.back() != '\\') {
            path += '\\';
        }
        appendEntryLog("local path resolved");
        return path.c_str();
    } catch (...) {
        appendEntryLog("local path threw an exception");
        return nullptr;
    }
}

static void appendEntryLog(const char *message)
{
    std::wstring logPath;
    try {
        logPath = ApplicationData::Current->LocalFolder->Path->Data();
        logPath += L"\\MetroidPrimeOrigins-entry.log";
    } catch (...) {
        OutputDebugStringA(message);
        OutputDebugStringA("\n");
        return;
    }

    HANDLE file = CreateFile2(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                              OPEN_ALWAYS, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, message, static_cast<DWORD>(std::strlen(message)), &written, nullptr);
        WriteFile(file, "\r\n", 2, &written, nullptr);
        CloseHandle(file);
    }
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
}

extern "C" void native_uwp_startup_log(const char *message)
{
    std::wstring logPath;
    try {
        logPath = ApplicationData::Current->LocalFolder->Path->Data();
        logPath += L"\\uwp-startup.log";
    } catch (...) {
        OutputDebugStringA(message);
        OutputDebugStringA("\n");
        return;
    }

    HANDLE file = CreateFile2(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                              OPEN_ALWAYS, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, message, static_cast<DWORD>(std::strlen(message)), &written, nullptr);
        WriteFile(file, "\r\n", 2, &written, nullptr);
        CloseHandle(file);
    }
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
}

extern "C" int native_uwp_main(int argc, char **argv);

int main(int argc, char **argv)
{
    appendEntryLog("SDL WinRT entry reached");
    int result = native_uwp_main(argc, argv);
    appendEntryLog("native_uwp_main returned");
    return result;
}
