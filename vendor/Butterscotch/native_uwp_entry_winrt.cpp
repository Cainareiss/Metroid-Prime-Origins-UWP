/*
 * Experimental clang-cl entry point for the SDL3-UWP shared runtime.
 * SDL_RunApp starts SDL's WinRT CoreApplication view; C++/WinRT replaces only
 * the app-side C++/CX projection used by the Windows API helpers below.
 */
#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>

#include <windows.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.Storage.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "native_uwp_gamepad.h"

using namespace winrt;
using namespace winrt::Windows::ApplicationModel;
using namespace winrt::Windows::Gaming::Input;
using namespace winrt::Windows::Storage;

extern "C" int native_uwp_main(int argc, char **argv);

static void appendEntryLog(const char *message);

static bool packageNameIs(const wchar_t *expected)
{
    try {
        return Package::Current().Id().Name() == expected;
    } catch (...) {
        return false;
    }
}

static bool toUtf8(const std::wstring &wide, std::string &utf8)
{
    if (wide.empty()) {
        utf8.clear();
        return true;
    }
    const int required = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1,
                                               nullptr, 0, nullptr, nullptr);
    if (required <= 1) return false;
    utf8.resize(static_cast<size_t>(required));
    if (!WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, &utf8[0], required,
                             nullptr, nullptr)) {
        utf8.clear();
        return false;
    }
    utf8.resize(static_cast<size_t>(required - 1));
    if (!utf8.empty() && utf8.back() != '\\') utf8.push_back('\\');
    return true;
}

extern "C" bool native_uwp_is_input_qa(void)
{
#ifdef BUTTERSCOTCH_REVAMPED_COMPAT
    return packageNameIs(L"ReVamped.Butterscotch.InputQA");
#else
    return false;
#endif
}

extern "C" int native_uwp_poll_gamepads(NativeUwpGamepadReading *readings,
                                          int capacity)
{
    static bool reportedFailure = false;
    if (!readings || capacity <= 0) return 0;
    try {
        auto gamepads = Gamepad::Gamepads();
        uint32_t count = gamepads.Size();
        if (count > static_cast<uint32_t>(capacity)) count = static_cast<uint32_t>(capacity);
        for (uint32_t i = 0; i < count; ++i) {
            const auto reading = gamepads.GetAt(i).GetCurrentReading();
            const uint64_t buttons = static_cast<uint64_t>(reading.Buttons);
            readings[i] = {};
            const GamepadButtons mapping[] = {
                GamepadButtons::A, GamepadButtons::B,
                GamepadButtons::X, GamepadButtons::Y,
                GamepadButtons::LeftShoulder, GamepadButtons::RightShoulder,
                GamepadButtons::None, GamepadButtons::None,
                GamepadButtons::View, GamepadButtons::Menu,
                GamepadButtons::LeftThumbstick, GamepadButtons::RightThumbstick,
                GamepadButtons::DPadUp, GamepadButtons::DPadDown,
                GamepadButtons::DPadLeft, GamepadButtons::DPadRight
            };
            for (uint32_t j = 0; j < sizeof(mapping) / sizeof(mapping[0]); ++j) {
                if (buttons & static_cast<uint64_t>(mapping[j])) {
                    readings[i].buttons |= (1u << j);
                }
            }
            readings[i].left_x = static_cast<float>(reading.LeftThumbstickX);
            readings[i].left_y = static_cast<float>(-reading.LeftThumbstickY);
            readings[i].right_x = static_cast<float>(reading.RightThumbstickX);
            readings[i].right_y = static_cast<float>(-reading.RightThumbstickY);
            readings[i].left_trigger = static_cast<float>(reading.LeftTrigger);
            readings[i].right_trigger = static_cast<float>(reading.RightTrigger);
        }
        return static_cast<int>(count);
    } catch (...) {
        if (!reportedFailure) {
            appendEntryLog("C++/WinRT Gamepad API failed; SDL fallback remains active");
            reportedFailure = true;
        }
        return 0;
    }
}

extern "C" int native_uwp_set_gamepad_vibration(int index, float left, float right)
{
    try {
        auto gamepads = Gamepad::Gamepads();
        if (index < 0 || static_cast<uint32_t>(index) >= gamepads.Size()) return 0;
        GamepadVibration vibration{};
        vibration.LeftMotor = left;
        vibration.RightMotor = right;
        gamepads.GetAt(static_cast<uint32_t>(index)).Vibration(vibration);
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" bool native_uwp_is_text_qa(void)
{
#ifdef BUTTERSCOTCH_REVAMPED_COMPAT
    return packageNameIs(L"ReVamped.Butterscotch.TextQA");
#else
    return false;
#endif
}

extern "C" const char *native_uwp_development_data_path(void)
{
    static std::string path;
    try {
        const auto package = Package::Current();
        if (!package.IsDevelopmentMode()) return nullptr;
        std::wstring config = package.InstalledLocation().Path().c_str();
        config += L"\\development-data-path.txt";
        HANDLE file = CreateFile2(config.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                  OPEN_EXISTING, nullptr);
        if (file == INVALID_HANDLE_VALUE) return nullptr;
        char buffer[4096];
        DWORD count = 0;
        const BOOL ok = ReadFile(file, buffer, sizeof(buffer) - 1, &count, nullptr);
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
    static std::string path;
    try {
        const std::wstring wide = Package::Current().InstalledLocation().Path().c_str();
        if (!toUtf8(wide, path)) {
            appendEntryLog("package path conversion returned no characters");
            return nullptr;
        }
        appendEntryLog("package installed path resolved");
        return path.c_str();
    } catch (...) {
        appendEntryLog("package installed path threw an exception");
        return nullptr;
    }
}

extern "C" const char *native_uwp_local_path(void)
{
    static std::string path;
    try {
        const std::wstring wide = ApplicationData::Current().LocalFolder().Path().c_str();
        if (!toUtf8(wide, path)) {
            appendEntryLog("local path conversion returned no characters");
            return nullptr;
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
        logPath = ApplicationData::Current().LocalFolder().Path().c_str();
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
        logPath = ApplicationData::Current().LocalFolder().Path().c_str();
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

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    return SDL_RunApp(0, nullptr, native_uwp_main, nullptr);
}
