#include <ctype.h>
#include "stdio_compat.h"

#include <SDL3/SDL.h>

#include "common.h"
#include "input_recording.h"
#include "platformdefs.h"
#include "gettime.h"
#include <ctype.h>
#include <stdbool.h>
#include "runner_mouse.h"
#ifdef BUTTERSCOTCH_UWP
#include "../../native_uwp_gamepad.h"
extern bool native_uwp_is_input_qa(void);
#endif

static Runner *g_runner;
static int32_t fbWidth, fbHeight;
static SDL_Surface* scr;
static SDL_Window *window;
static SDL_Gamepad* openControllers[MAX_GAMEPADS];
#ifdef BUTTERSCOTCH_UWP
static unsigned uwpLoggedMovementEvents;
static unsigned uwpLoggedVibrationEvents;
static uint64_t uwpVibrationEnd;
static float uwpVibrationStrength;

void native_uwp_request_gamepad_vibration(float strength, float pan, int durationFrames) {
    if (strength < 0.0f) strength = 0.0f;
    if (strength > 1.0f) strength = 1.0f;
    if (pan < -1.0f) pan = -1.0f;
    if (pan > 1.0f) pan = 1.0f;
    if (durationFrames <= 0 || strength <= 0.0f) return;
    if (durationFrames > 600) durationFrames = 600;
    uint64_t now = nowNanos();
    // Do not let weak movement effects interrupt a stronger damage effect.
    if (uwpVibrationEnd > now && strength < uwpVibrationStrength) return;
    float left = strength * (pan > 0.0f ? 1.0f - pan : 1.0f);
    float right = strength * (pan < 0.0f ? 1.0f + pan : 1.0f);
    unsigned durationMs = (unsigned)((durationFrames * 1000 + 59) / 60);
    if (native_uwp_set_gamepad_vibration(0, left, right)) {
        uwpVibrationEnd = now + (uint64_t)durationMs * 1000000ULL;
        uwpVibrationStrength = strength;
        if (uwpLoggedVibrationEvents++ < 20)
            logInfo("UWP RUMBLE: left=%.2f right=%.2f duration_ms=%u\n", left, right, durationMs);
    } else if (openControllers[0]) {
        if (SDL_RumbleGamepad(openControllers[0], (Uint16)(left * 65535.0f),
                              (Uint16)(right * 65535.0f), durationMs)) {
            uwpVibrationEnd = now + (uint64_t)durationMs * 1000000ULL;
            uwpVibrationStrength = strength;
        }
    }
}
#endif

static void openGamepad(SDL_JoystickID instanceId) {
    for (int i = 0; i < MAX_GAMEPADS; ++i) {
        if (openControllers[i] != NULL) {
            SDL_Joystick* joy = SDL_GetGamepadJoystick(openControllers[i]);
            if (joy != NULL && SDL_GetJoystickID(joy) == instanceId) return;
        }
    }

    for (int i = 0; i < MAX_GAMEPADS; ++i) {
        if (openControllers[i] == NULL) {
            openControllers[i] = SDL_OpenGamepad(instanceId);
#ifdef BUTTERSCOTCH_UWP
            if (openControllers[i] != NULL) {
                const char* name = SDL_GetGamepadName(openControllers[i]);
                logInfo("UWP INPUT: opened gamepad id=%d slot=%d name='%s'\n",
                        (int)instanceId, i, name != NULL ? name : "unknown");
            } else {
                logWarn("UWP INPUT: failed to open gamepad id=%d: %s\n",
                        (int)instanceId, SDL_GetError());
            }
#endif
            return;
        }
    }
}

static const int SDL_TO_GML_BUTTON[SDL_GAMEPAD_BUTTON_COUNT] = {
    [SDL_GAMEPAD_BUTTON_SOUTH]          = 0,
    [SDL_GAMEPAD_BUTTON_EAST]           = 1,
    [SDL_GAMEPAD_BUTTON_WEST]           = 2,
    [SDL_GAMEPAD_BUTTON_NORTH]          = 3,
    [SDL_GAMEPAD_BUTTON_BACK]           = 8,
    [SDL_GAMEPAD_BUTTON_GUIDE]          = 16,
    [SDL_GAMEPAD_BUTTON_START]          = 9,
    [SDL_GAMEPAD_BUTTON_LEFT_STICK]     = 10,
    [SDL_GAMEPAD_BUTTON_RIGHT_STICK]    = 11,
    [SDL_GAMEPAD_BUTTON_LEFT_SHOULDER]  = 4,
    [SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = 5,
    [SDL_GAMEPAD_BUTTON_DPAD_UP]        = 12,
    [SDL_GAMEPAD_BUTTON_DPAD_DOWN]      = 13,
    [SDL_GAMEPAD_BUTTON_DPAD_LEFT]      = 14,
    [SDL_GAMEPAD_BUTTON_DPAD_RIGHT]     = 15,
};

static SDL_Window *tryOpenWindow(int reqW, int reqH, const char* title, Uint32 flags) {
    if (gfx == SOFTWARE) {
        return SDL_CreateWindow(
            title,
            reqW,
            reqH,
            flags
        );
    }
    if (gfx == LEGACY_GL) {
        SDL_GL_ResetAttributes();
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 1);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);

        SDL_Window *newWindow = SDL_CreateWindow(
            title,
            reqW,
            reqH,
            flags
        );

        if (newWindow) {
            if (SDL_GL_CreateContext(newWindow)) {
                return newWindow;
            }
            SDL_DestroyWindow(newWindow);
        }
        return NULL;
    }
    for (size_t i = 0; i < sizeof(GLCommon_versions)/sizeof(GLCommon_versions[0]); i++) {
        SDL_Window *newWindow;
        int contextFlags = 0;

#ifdef BUTTERSCOTCH_UWP
        // The Xbox package ships Mesa's WGL implementation. GLES candidates
        // route SDL through EGL and can mask the useful WGL failure with an
        // unrelated "Could not initialize OpenGL / GLES library" error.
        if (GLCommon_versions[i].gles) {
            logInfo("UWP GL: skipping GLES %u.%u; using packaged Mesa WGL\n",
                    (unsigned)GLCommon_versions[i].major,
                    (unsigned)GLCommon_versions[i].minor);
            continue;
        }
#endif

        SDL_GL_ResetAttributes();
#ifndef NDEBUG
        contextFlags |= SDL_GL_CONTEXT_DEBUG_FLAG;
#endif

        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, GLCommon_versions[i].major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, GLCommon_versions[i].minor);

        if (GLCommon_versions[i].gles) {
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        } else {
            if (GLCommon_versions[i].major >= 3) {
#ifdef BUTTERSCOTCH_UWP
                if (GLCommon_versions[i].major > 3 || GLCommon_versions[i].minor >= 2) {
                    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                                        SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
                }
#else
                if (GLCommon_versions[i].major == 3 && GLCommon_versions[i].minor == 2) {
                    contextFlags |= SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG;
                }
#endif
            } else {
                SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
            }
        }

        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, contextFlags);

#ifdef BUTTERSCOTCH_UWP
        logInfo("UWP GL: trying desktop OpenGL %u.%u\n",
                (unsigned)GLCommon_versions[i].major,
                (unsigned)GLCommon_versions[i].minor);
#endif
        newWindow = SDL_CreateWindow(
            title,
            reqW,
            reqH,
            flags
        );

        if (newWindow) {
            if (SDL_GL_CreateContext(newWindow)) {
#ifdef BUTTERSCOTCH_UWP
                logInfo("UWP GL: desktop OpenGL %u.%u context created\n",
                        (unsigned)GLCommon_versions[i].major,
                        (unsigned)GLCommon_versions[i].minor);
#endif
                return newWindow;
            }
#ifdef BUTTERSCOTCH_UWP
            logWarn("UWP GL: context %u.%u failed: %s\n",
                    (unsigned)GLCommon_versions[i].major,
                    (unsigned)GLCommon_versions[i].minor, SDL_GetError());
#endif
            SDL_DestroyWindow(newWindow);
#ifdef BUTTERSCOTCH_UWP
        } else {
            logWarn("UWP GL: window/context setup %u.%u failed: %s\n",
                    (unsigned)GLCommon_versions[i].major,
                    (unsigned)GLCommon_versions[i].minor, SDL_GetError());
#endif
        }

    }
    return NULL;
}

void platformSetWindowTitle(const char* title) {
    char windowTitle[256];
    snprintf(windowTitle, sizeof(windowTitle), "Butterscotch - %s", title);
    SDL_SetWindowTitle(window, windowTitle);
}

bool platformSetGamepadVibration(int32_t slot, float leftMotor, float rightMotor) {
    if (slot < 0 || slot >= MAX_GAMEPADS) return false;
    if (leftMotor < 0.0f) leftMotor = 0.0f;
    if (leftMotor > 1.0f) leftMotor = 1.0f;
    if (rightMotor < 0.0f) rightMotor = 0.0f;
    if (rightMotor > 1.0f) rightMotor = 1.0f;
#ifdef BUTTERSCOTCH_UWP
    if (native_uwp_set_gamepad_vibration(slot, leftMotor, rightMotor)) return true;
#endif
    if (openControllers[slot] == NULL) return false;
    return SDL_RumbleGamepad(openControllers[slot], (Uint16)(leftMotor * 65535.0f),
                             (Uint16)(rightMotor * 65535.0f), UINT32_MAX);
}

bool platformGetWindowSize(int32_t* outW, int32_t* outH) {
    if (!outW || !outH) return false;
#ifdef BUTTERSCOTCH_UWP
    // CoreWindow's drawable size is controlled by the system; it need not
    // match the game's requested window size (including window_set_size).
    int pixelW = 0, pixelH = 0;
    if (window && SDL_GetWindowSizeInPixels(window, &pixelW, &pixelH) && pixelW > 0 && pixelH > 0) {
        fbWidth = pixelW;
        fbHeight = pixelH;
    }
#endif
    *outW = fbWidth;
    *outH = fbHeight;
    return true;
}

bool platformGetScaledWindowSize(int32_t* outW, int32_t* outH) {
    return platformGetWindowSize(outW, outH);
}

void platformSetWindowSize(int32_t width, int32_t height) {
    if (width <= 0 || height <= 0) return;
    fbWidth = width;
    fbHeight = height;
    SDL_SetWindowSize(window, width, height);
    if (gfx == SOFTWARE)
        scr = SDL_GetWindowSurface(window);
}

static bool platformGetWindowPosition(int32_t* outX, int32_t* outY) {
    if (!outX || !outY) return false;
    return SDL_GetWindowPosition(window, outX, outY);
}

static void platformSetWindowPosition(int32_t x, int32_t y) {
    SDL_SetWindowPosition(window, x, y);
}

void platformGetMousePos(double *xPos, double *yPos) {
    if (!xPos || !yPos) return;
    float mx = 0, my = 0;
    SDL_GetMouseState(&mx, &my);
    *xPos = (double)mx;
    *yPos = (double)my;
}

static bool platformGetWindowFocus(void) {
    return SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS;
}

bool platformInit(int reqW, int reqH, const char *title, bool headless) {
    // Init SDL
#ifdef BUTTERSCOTCH_UWP
    // This SDL fork defaults WGI to off, leaving UWP without a physical
    // gamepad driver. The hint must be set before the joystick subsystem starts.
    if (!SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "1")) {
        logWarn("UWP INPUT: could not enable Windows.Gaming.Input hint\n");
    }
    logInfo("UWP INPUT: Windows.Gaming.Input hint=%s\n",
            SDL_GetHint(SDL_HINT_JOYSTICK_WGI) ? SDL_GetHint(SDL_HINT_JOYSTICK_WGI) : "unset");
    if (!SDL_SetHint(SDL_HINT_OPENGL_LIBRARY, "opengl32.dll")) {
        logWarn("UWP GL: could not set packaged OpenGL library hint\n");
    }
    logInfo("UWP GL: OpenGL library=%s\n",
            SDL_GetHint(SDL_HINT_OPENGL_LIBRARY) ? SDL_GetHint(SDL_HINT_OPENGL_LIBRARY) : "unset");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMEPAD)) {
        logError("Failed to initialize SDL: %s\n", SDL_GetError());
        return false;
    }

    for (int i = 0; i < MAX_GAMEPADS; i++) {
        openControllers[i] = NULL;
    }

    // SDL only guarantees add events for devices connected after startup on
    // some platforms. Enumerate already-connected Xbox/game controllers too.
    int gamepadCount = 0;
    SDL_JoystickID* gamepadIds = SDL_GetGamepads(&gamepadCount);
#ifdef BUTTERSCOTCH_UWP
    logInfo("UWP INPUT: initial gamepad count=%d\n", gamepadCount);
#endif
    if (gamepadIds != NULL) {
        for (int i = 0; i < gamepadCount && i < MAX_GAMEPADS; ++i) {
            openGamepad(gamepadIds[i]);
        }
        SDL_free(gamepadIds);
    }

    Uint32 flags = (gfx == SOFTWARE ? 0 : SDL_WINDOW_OPENGL) | (headless ? SDL_WINDOW_HIDDEN : SDL_WINDOW_RESIZABLE);
    fbWidth = reqW;
    fbHeight = reqH;

    window = tryOpenWindow(fbWidth, fbHeight, title, flags);

    if (!window && gfx != SOFTWARE) {
        logError("Fatal: Could not open window: %s\n", SDL_GetError());
        return false;
    }

    if (!window && gfx == SOFTWARE) {
        const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        if (mode != NULL) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "%dx%d unavailable, falling back to %dx%d: %s",
                        fbWidth, fbHeight, mode->w, mode->h, SDL_GetError());

            fbWidth = mode->w;
            fbHeight = mode->h;

            window = SDL_CreateWindow(title, fbWidth, fbHeight, flags);
        }
    }
    if (!window) {
        logError("Fatal: Could not set any video mode: %s\n", SDL_GetError());
        return false;
    }
    if (gfx != SOFTWARE) {
        SDL_GL_SetSwapInterval(0); // disable vsync
    } else
        scr = SDL_GetWindowSurface(window);

    return true;
}

void platformExit(void) {
#ifdef BUTTERSCOTCH_UWP
    if (uwpVibrationEnd) native_uwp_set_gamepad_vibration(0, 0.0f, 0.0f);
    uwpVibrationEnd = 0;
#endif
    SDL_Quit();
}

static void platformSetCursor(int32_t cursorType) {
    if (cursorType == GML_CR_NONE) {
        SDL_HideCursor();
        return;
    }
    SDL_ShowCursor();

    SDL_SystemCursor sdlCursor;
    switch (cursorType) {
        case GML_CR_CROSS: sdlCursor = SDL_SYSTEM_CURSOR_CROSSHAIR; break;
        case GML_CR_BEAM: sdlCursor = SDL_SYSTEM_CURSOR_TEXT; break;
        case GML_CR_SIZE_NESW: sdlCursor = SDL_SYSTEM_CURSOR_NESW_RESIZE; break;
        case GML_CR_SIZE_NS: sdlCursor = SDL_SYSTEM_CURSOR_NS_RESIZE; break;
        case GML_CR_SIZE_NWSE: sdlCursor = SDL_SYSTEM_CURSOR_NWSE_RESIZE; break;
        case GML_CR_SIZE_WE: sdlCursor = SDL_SYSTEM_CURSOR_EW_RESIZE; break;
        case GML_CR_HOURGLASS: sdlCursor = SDL_SYSTEM_CURSOR_WAIT; break;
        case GML_CR_DRAG: sdlCursor = SDL_SYSTEM_CURSOR_POINTER; break;
        case GML_CR_APPSTART: sdlCursor = SDL_SYSTEM_CURSOR_PROGRESS; break;
        case GML_CR_HANDPOINT: sdlCursor = SDL_SYSTEM_CURSOR_POINTER; break;
        case GML_CR_SIZE_ALL: sdlCursor = SDL_SYSTEM_CURSOR_MOVE; break;
        default: sdlCursor = SDL_SYSTEM_CURSOR_DEFAULT; break;
    }

    SDL_Cursor* cursor = SDL_CreateSystemCursor(sdlCursor);
    if (cursor) {
        SDL_SetCursor(cursor);
    }
}

void platformInitFunctions(Runner *runner) {
    g_runner = runner;
    runner->windowHasFocus = platformGetWindowFocus;
    runner->setCursor = platformSetCursor;
    runner->getWindowPosition = platformGetWindowPosition;
    runner->setWindowPosition = platformSetWindowPosition;
    runner->currentCursor = GML_CR_DEFAULT;
}

#ifdef ENABLE_SW_RENDERER

static SDL_Surface* nextFb = NULL;

void Runner_setNextFrame(uint32_t* framebuffer, int width, int height) {
    if (nextFb) {
        SDL_DestroySurface(nextFb);
        nextFb = NULL;
    }

    nextFb = SDL_CreateSurfaceFrom(
        width,
        height,
        SDL_PIXELFORMAT_XRGB8888,
        framebuffer,
        width * 4
    );
}

#endif

void platformSwapBuffers(void) {
#ifdef ENABLE_SW_RENDERER
    if(gfx == SOFTWARE) {
        SDL_BlitSurface(nextFb, NULL, scr, NULL);
        SDL_UpdateWindowSurface(window);
    }
#endif
#if defined(ENABLE_LEGACY_GL) || defined(ENABLE_MODERN_GL)
    if (gfx == LEGACY_GL || gfx == MODERN_GL)
        SDL_GL_SwapWindow(window);
#endif
}

#if defined(ENABLE_MODERN_GL) || defined(ENABLE_LEGACY_GL)

void *platformGetProcAddress(const char *name) {
    return SDL_GL_GetProcAddress(name);
}

#endif

static int32_t SDLKeyToGml(int sdlkey) {
    // Letters and numbers are the same as GML
    if (sdlkey >= 'a' && sdlkey <= 'z') return toupper(sdlkey);
    if (sdlkey >= '0' && sdlkey <= '9') return sdlkey;
    // Special keys need mapping
    switch (sdlkey) {
        case SDLK_ESCAPE:    return VK_ESCAPE;
        case SDLK_RETURN:    return VK_ENTER;
        case SDLK_TAB:       return VK_TAB;
        case SDLK_BACKSPACE: return VK_BACKSPACE;
        case SDLK_SPACE:     return VK_SPACE;
        case SDLK_LSHIFT:    return VK_LSHIFT;
        case SDLK_RSHIFT:    return VK_RSHIFT;
        case SDLK_LCTRL:     return VK_LCONTROL;
        case SDLK_RCTRL:     return VK_RCONTROL;
        case SDLK_LALT:      return VK_LMENU;
        case SDLK_RALT:      return VK_RMENU;
        case SDLK_UP:        return VK_UP;
        case SDLK_DOWN:      return VK_DOWN;
        case SDLK_LEFT:      return VK_LEFT;
        case SDLK_RIGHT:     return VK_RIGHT;
        case SDLK_F1:        return VK_F1;
        case SDLK_F2:        return VK_F2;
        case SDLK_F3:        return VK_F3;
        case SDLK_F4:        return VK_F4;
        case SDLK_F5:        return VK_F5;
        case SDLK_F6:        return VK_F6;
        case SDLK_F7:        return VK_F7;
        case SDLK_F8:        return VK_F8;
        case SDLK_F9:        return VK_F9;
        case SDLK_F10:       return VK_F10;
        case SDLK_F11:       return VK_F11;
        case SDLK_F12:       return VK_F12;
        case SDLK_INSERT:    return VK_INSERT;
        case SDLK_DELETE:    return VK_DELETE;
        case SDLK_HOME:      return VK_HOME;
        case SDLK_END:       return VK_END;
        case SDLK_PAGEUP:    return VK_PAGEUP;
        case SDLK_PAGEDOWN:  return VK_PAGEDOWN;
        default:             return -1; // Unknown
    }
}

static uint32_t utf8_to_codepoint(const char *s) {
    const unsigned char *p = (const unsigned char *)s;

    if (p[0] < 0x80)
        return p[0];

    if ((p[0] & 0xE0) == 0xC0)
        return ((p[0] & 0x1F) << 6) |
               (p[1] & 0x3F);

    if ((p[0] & 0xF0) == 0xE0)
        return ((p[0] & 0x0F) << 12) |
               ((p[1] & 0x3F) << 6) |
               (p[2] & 0x3F);

    if ((p[0] & 0xF8) == 0xF0)
        return ((p[0] & 0x07) << 18) |
               ((p[1] & 0x3F) << 12) |
               ((p[2] & 0x3F) << 6) |
               (p[3] & 0x3F);

    return 0xFFFD; // replacement character
}

static int32_t SDLMouseButtonToGml(int sdlButton) {
    switch (sdlButton) {
        case SDL_BUTTON_LEFT: return GML_MB_LEFT;
        case SDL_BUTTON_RIGHT: return GML_MB_RIGHT;
        case SDL_BUTTON_MIDDLE: return GML_MB_MIDDLE;
        default: return -1;
    }
}

enum {
    IDX_LT = 6,
    IDX_RT = 7,
};

static void mapSdl3ToGml(SDL_Gamepad* gp, GamepadSlot* slot) {
    for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++) {
        int gmlIdx = SDL_TO_GML_BUTTON[i];

        if (gmlIdx == 0 && i != SDL_GAMEPAD_BUTTON_SOUTH) continue;

        slot->buttonDown[gmlIdx] = SDL_GetGamepadButton(gp, (SDL_GamepadButton)i);
        slot->buttonValue[gmlIdx] = slot->buttonDown[gmlIdx] ? 1.0f : 0.0f;
    }

    const float invMaxAxis = 1.0f / 32767.0f;

    float lt = (float)SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) * invMaxAxis;
    float rt = (float)SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) * invMaxAxis;

    lt = SDL_clamp(lt, 0.0f, 1.0f);
    rt = SDL_clamp(rt, 0.0f, 1.0f);

    slot->buttonValue[IDX_LT] = lt;
    slot->buttonValue[IDX_RT] = rt;

    slot->buttonDown[IDX_LT] = (lt >= slot->triggerThreshold);
    slot->buttonDown[IDX_RT] = (rt >= slot->triggerThreshold);

    slot->axisValue[0] = (float)SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX) * invMaxAxis;
    slot->axisValue[1] = (float)SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY) * invMaxAxis;
    slot->axisValue[2] = (float)SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX) * invMaxAxis;
    slot->axisValue[3] = (float)SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY) * invMaxAxis;
}

static void syncModifierKeyState(void) {
    RunnerKeyboardState* kb = g_runner->keyboard;
    const int keys[][3] = {
        {VK_SHIFT, VK_LSHIFT, VK_RSHIFT},
        {VK_CONTROL, VK_LCONTROL, VK_RCONTROL},
        {VK_ALT, VK_LMENU, VK_RMENU}
    };
    for (int i = 0; i < 3; ++i) {
        bool held = RunnerKeyboard_check(kb, keys[i][1]) || RunnerKeyboard_check(kb, keys[i][2]);
        if (held && !RunnerKeyboard_check(kb, keys[i][0]))
            RunnerKeyboard_onKeyDown(kb, keys[i][0]);
        else if (!held && RunnerKeyboard_check(kb, keys[i][0]))
            RunnerKeyboard_onKeyUp(kb, keys[i][0]);
    }
}

static void clearPlatformInputState(void) {
    if (g_runner == nullptr) return;

    RunnerKeyboard_clear(g_runner->keyboard, VK_ANYKEY);
    RunnerMouse_clear(g_runner->mouse, GML_MB_ANY);
#ifdef BUTTERSCOTCH_UWP
    if (uwpVibrationEnd) native_uwp_set_gamepad_vibration(0, 0.0f, 0.0f);
    uwpVibrationEnd = 0;
    uwpVibrationStrength = 0.0f;
    logInfo("UWP INPUT: focus lost; cleared held keyboard, mouse, and gamepad state\n");
#endif

    // SDL may not deliver KEY_UP / button-up events after a UWP focus or
    // suspend transition. Clear both held and edge state so the game cannot
    // keep walking/crouching when it becomes active again.
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        GamepadSlot* slot = &g_runner->gamepads->slots[i];
        memset(slot->buttonDownPrev, 0, sizeof(slot->buttonDownPrev));
        memset(slot->buttonDown, 0, sizeof(slot->buttonDown));
        memset(slot->buttonPressed, 0, sizeof(slot->buttonPressed));
        memset(slot->buttonReleased, 0, sizeof(slot->buttonReleased));
        memset(slot->buttonValue, 0, sizeof(slot->buttonValue));
        memset(slot->axisValue, 0, sizeof(slot->axisValue));
    }
}

bool platformHandleEvents(void) {
    bool should_exit = false;
#ifdef BUTTERSCOTCH_UWP
    if (uwpVibrationEnd && nowNanos() >= uwpVibrationEnd) {
        native_uwp_set_gamepad_vibration(0, 0.0f, 0.0f);
        uwpVibrationEnd = 0;
        uwpVibrationStrength = 0.0f;
    }
#endif
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch(e.type) {
            case SDL_EVENT_KEY_DOWN:
                // During playback, suppress real keyboard input
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                if (e.key.repeat != 0)
                    break;
                RunnerKeyboard_onKeyDown(g_runner->keyboard, SDLKeyToGml(e.key.key));
                syncModifierKeyState();
#ifdef BUTTERSCOTCH_UWP
                {
                    int32_t key = SDLKeyToGml(e.key.key);
                    if (uwpLoggedMovementEvents < 128 &&
                        (key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN ||
                         key == 'A' || key == 'D' || key == 'S' || key == 'W')) {
                        logInfo("UWP KEY EVENT: down sdl=%d mapped=%d repeat=%d held=%d pressed=%d\n",
                                (int)e.key.key, key, (int)e.key.repeat,
                                RunnerKeyboard_check(g_runner->keyboard, key) ? 1 : 0,
                                RunnerKeyboard_checkPressed(g_runner->keyboard, key) ? 1 : 0);
                        uwpLoggedMovementEvents++;
                    }
                }
#endif
                break;
            case SDL_EVENT_KEY_UP:
                // During playback, suppress real keyboard input
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                RunnerKeyboard_onKeyUp(g_runner->keyboard, SDLKeyToGml(e.key.key));
                syncModifierKeyState();
#ifdef BUTTERSCOTCH_UWP
                {
                    int32_t key = SDLKeyToGml(e.key.key);
                    if (uwpLoggedMovementEvents < 128 &&
                        (key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN ||
                         key == 'A' || key == 'D' || key == 'S' || key == 'W')) {
                        logInfo("UWP KEY EVENT: up sdl=%d mapped=%d held=%d released=%d\n",
                                (int)e.key.key, key,
                                RunnerKeyboard_check(g_runner->keyboard, key) ? 1 : 0,
                                RunnerKeyboard_checkReleased(g_runner->keyboard, key) ? 1 : 0);
                        uwpLoggedMovementEvents++;
                    }
                }
#endif
                break;
            case SDL_EVENT_TEXT_INPUT:
                // During playback, suppress real keyboard input
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                RunnerKeyboard_onCharacter(g_runner->keyboard, utf8_to_codepoint(e.text.text));
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: {
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                int32_t gmlBtn = SDLMouseButtonToGml(e.button.button);
                if (gmlBtn >= 0) RunnerMouse_onButtonDown(g_runner->mouse, gmlBtn);
            } break;
            case SDL_EVENT_MOUSE_BUTTON_UP: {
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                int32_t gmlBtn = SDLMouseButtonToGml(e.button.button);
                if (gmlBtn >= 0) RunnerMouse_onButtonUp(g_runner->mouse, gmlBtn);
            } break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                if (e.wheel.y != 0)
                    RunnerMouse_onWheel(g_runner->mouse, (float)e.wheel.y);
                break;
            case SDL_EVENT_WINDOW_RESIZED:
                fbWidth = e.window.data1;
                fbHeight = e.window.data2;
                if (gfx == SOFTWARE)
                    scr = SDL_GetWindowSurface(window);
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
            case SDL_EVENT_WINDOW_HIDDEN:
                clearPlatformInputState();
                break;
            case SDL_EVENT_GAMEPAD_ADDED: {
                openGamepad(e.cdevice.which);
                break;
            }
            case SDL_EVENT_GAMEPAD_REMOVED: {
                int instanceId = e.cdevice.which;
                repeat(MAX_GAMEPADS, i) {
                    if (openControllers[i]) {
                        SDL_Joystick* joy = SDL_GetGamepadJoystick(openControllers[i]);
                        if (joy && SDL_GetJoystickID(joy) == (SDL_JoystickID) instanceId) {
                            SDL_CloseGamepad(openControllers[i]);
                            openControllers[i] = NULL;
                            break;
                        }
                    }
                }
                break;
            }
            case SDL_EVENT_QUIT:
                should_exit = true;
                break;
            default:
                break;
        }
    }

    g_runner->gamepads->connectedCount = 0;
#ifdef BUTTERSCOTCH_UWP
    NativeUwpGamepadReading nativePads[MAX_GAMEPADS] = {0};
    int nativeCount = native_uwp_poll_gamepads(nativePads, MAX_GAMEPADS);
    // Isolated QA container only: F9 injects a held Xbox A through the same
    // normalized gamepad path, allowing repeatable end-to-end testing.
    if (native_uwp_is_input_qa() && RunnerKeyboard_check(g_runner->keyboard, VK_F9)) {
        if (nativeCount == 0) nativeCount = 1;
        nativePads[0].buttons |= 1u;
    }
    static int lastNativeCount = -1;
    if (nativeCount != lastNativeCount) {
        logInfo("UWP INPUT: direct Windows.Gaming.Input gamepads=%d\n", nativeCount);
        lastNativeCount = nativeCount;
    }
#endif
    for (int slotIdx = 0; slotIdx < MAX_GAMEPADS; slotIdx++) {
        GamepadSlot* slot = g_runner->gamepads->slots + slotIdx;
        SDL_Gamepad* gp = openControllers[slotIdx];

        memcpy(slot->buttonDownPrev, slot->buttonDown, sizeof(slot->buttonDown));
        memset(slot->buttonDown, 0, sizeof(slot->buttonDown));
        memset(slot->buttonPressed, 0, sizeof(slot->buttonPressed));
        memset(slot->buttonReleased, 0, sizeof(slot->buttonReleased));
        memset(slot->buttonValue, 0, sizeof(slot->buttonValue));
        memset(slot->axisValue, 0, sizeof(slot->axisValue));

        bool useNative = false;
#ifdef BUTTERSCOTCH_UWP
        useNative = nativeCount > 0 && slotIdx < nativeCount;
#endif
        if (useNative || (gp && SDL_GamepadConnected(gp)
#ifdef BUTTERSCOTCH_UWP
                          && nativeCount == 0
#endif
                          )) {
            slot->connected = true;
            slot->jid = slotIdx;

#ifdef BUTTERSCOTCH_UWP
            if (useNative) {
                NativeUwpGamepadReading *r = &nativePads[slotIdx];
                strncpy(slot->description, "Xbox Wireless Controller", sizeof(slot->description) - 1);
                strncpy(slot->guid, "030000005e0400008e02000014010000", sizeof(slot->guid) - 1);
                for (int btn = 0; btn < GP_BUTTON_COUNT; ++btn) {
                    slot->buttonDown[btn] = (r->buttons & (1u << btn)) != 0;
                    slot->buttonValue[btn] = slot->buttonDown[btn] ? 1.0f : 0.0f;
                }
                slot->buttonValue[IDX_LT] = r->left_trigger;
                slot->buttonValue[IDX_RT] = r->right_trigger;
                slot->buttonDown[IDX_LT] = r->left_trigger >= slot->triggerThreshold;
                slot->buttonDown[IDX_RT] = r->right_trigger >= slot->triggerThreshold;
                slot->axisValue[0] = r->left_x; slot->axisValue[1] = r->left_y;
                slot->axisValue[2] = r->right_x; slot->axisValue[3] = r->right_y;
            } else
#endif
            {
            const char* name = SDL_GetGamepadName(gp);
            if (name != NULL) {
                strncpy(slot->description, name, sizeof(slot->description) - 1);
                slot->description[sizeof(slot->description) - 1] = '\0';
            } else {
                slot->description[0] = '\0';
            }

            char guidStr[64] = {0};
            SDL_Joystick* joy = SDL_GetGamepadJoystick(gp);
            if (joy) {
                SDL_GUIDToString(SDL_GetJoystickGUID(joy), guidStr, sizeof(guidStr));
            }
            strncpy(slot->guid, guidStr, sizeof(slot->guid) - 1);
            slot->guid[sizeof(slot->guid) - 1] = '\0';

            mapSdl3ToGml(gp, slot);
            }

            for (int btn = 0; GP_BUTTON_COUNT > btn; btn++) {
                bool wasDown = slot->buttonDownPrev[btn];
                slot->buttonPressed[btn] = (slot->buttonDown[btn] && !wasDown);
                slot->buttonReleased[btn] = (!slot->buttonDown[btn] && wasDown);
#ifdef BUTTERSCOTCH_UWP
                if (slot->buttonPressed[btn]) {
                    logInfo("UWP INPUT: gamepad slot=%d button=%d pressed\n", slotIdx, btn);
                }
#endif
            }
            g_runner->gamepads->connectedCount++;
        } else {
            if (gp
#ifdef BUTTERSCOTCH_UWP
                && nativeCount == 0
#endif
                ) {
                SDL_CloseGamepad(gp);
                openControllers[slotIdx] = NULL;
            }
            slot->connected = false;
            slot->guid[0] = '\0';
        }
    }

    return should_exit;
}

void platformSleepUntil(uint64_t time) {
    int64_t remaining = time - nowNanos();
    if (remaining > 0) {
        SDL_DelayPrecise((Uint64)remaining);
    }
}
