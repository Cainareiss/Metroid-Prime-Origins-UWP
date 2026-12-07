#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <SDL3/SDL.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "platformdefs.h"

extern "C" {
int loop(CommandLineArgs args, const char *argv0);
void freeCommandLineArgs(CommandLineArgs *args);
const char *native_uwp_installed_path(void);
const char *native_uwp_local_path(void);
const char *native_uwp_development_data_path(void);
void native_uwp_startup_log(const char *message);
}

static void startupLog(const std::string &path, const std::string &message) {
    (void)path;
    std::ofstream file(path, std::ios::app);
    if (file.is_open()) {
        file << message << "\n";
    }
    native_uwp_startup_log(message.c_str());
    OutputDebugStringA((message + "\n").c_str());
}

static void probePackagedGraphicsLibraries(const std::string &logPath) {
    // SDL3-UWP loads the Mesa OpenGL implementation dynamically. Probe it
    // before SDL creates the window so the Xbox log preserves the loader's
    // actual Win32 error instead of only SDL's generic GL/GLES message.
    static const wchar_t *const libraries[] = {
        L"opengl32.dll",
        L"libgallium_wgl.dll",
        L"z-1.dll",
        L"dxil.dll",
        L"dxcompiler.dll",
        L"libEGL.dll",
        L"libGLESv2.dll",
        L"libGLESv1_CM.dll",
    };
    HMODULE handles[sizeof(libraries) / sizeof(libraries[0])] = {};
    size_t loaded = 0;

    for (const wchar_t *library : libraries) {
        SetLastError(ERROR_SUCCESS);
        HMODULE handle = LoadPackagedLibrary(library, 0);
        if (handle != nullptr) {
            handles[loaded++] = handle;
            std::wstring name(library);
            std::string message = "UWP DLL probe: " +
                std::string(name.begin(), name.end()) + " loaded";
            startupLog(logPath, message);
        } else {
            const DWORD error = GetLastError();
            std::wstring name(library);
            startupLog(logPath, "UWP DLL probe: " +
                std::string(name.begin(), name.end()) +
                " failed, win32=" + std::to_string(error));
        }
    }

    while (loaded > 0) {
        FreeLibrary(handles[--loaded]);
    }
}

extern "C" int native_uwp_main(int argc, char **argv) {
    (void)argc;

    // SDL_GetBasePath() is not populated by the prebuilt SDL3-UWP runtime in
    // this host.  Ask WinRT for the package location through the /ZW entry
    // translation unit instead, so data.win is resolved from the MSIX itself.
    const char *basePathRaw = native_uwp_installed_path();
    if (basePathRaw == nullptr) {
        OutputDebugStringA("Metroid Prime Origins: package installed path failed.\n");
        return 1;
    }
    std::string basePath(basePathRaw);

    const char *savePathRaw = native_uwp_local_path();
    std::string savePath = savePathRaw != nullptr ? savePathRaw : basePath;

    const std::string logPath = savePath + "uwp-startup.log";
    startupLog(logPath, "entered native_uwp_main");
    startupLog(logPath, "basePath=" + basePath);
    startupLog(logPath, "savePath=" + savePath);

    probePackagedGraphicsLibraries(logPath);

    std::string dataWinPath = basePath + "data.win";
    if (const char *developmentPath = native_uwp_development_data_path()) {
        dataWinPath = developmentPath;
    }
    startupLog(logPath, "dataWinPath=" + dataWinPath);

    CommandLineArgs args = {};
    args.dataWinPath = dataWinPath.c_str();
    args.saveFolder = savePath.c_str();
    args.exitAtFrame = -1;
    args.speedMultiplier = 1.0;
    args.fastForwardSpeed = 0.0;
    // Execute the Windows data.win with its Windows GML platform semantics.
    // Its Input library does not recognize os_uwp and disables keyboard/mouse
    // for that value. SDL still supplies the actual UWP keyboard/gamepad events.
    args.osType = OS_WINDOWS;
    args.windowWidth = 0;
    args.windowHeight = 0;
    args.widescreenAspect = 0.0f;
    args.loadType = DATAWINLOADTYPE_LOAD_IN_MEMORY_AHEAD_OF_TIME;
    args.lazyRooms = false;
    // Upload texture pages on demand instead of decoding the whole game at startup.
    args.lazyTextures = true;
    args.lazyAudio = false;
    args.profilerFramesBetween = 0;
    args.renderer = MODERN_GL;
    args.headless = false;
    args.disableLogColours = true;

    startupLog(logPath, "calling Butterscotch loop");
    int result = loop(args, argv != nullptr && argv[0] != nullptr ? argv[0] : "MetroidPrimeOrigins.exe");
    std::ostringstream resultMessage;
    resultMessage << "Butterscotch loop returned " << result;
    startupLog(logPath, resultMessage.str());
    freeCommandLineArgs(&args);
    return result;
}
