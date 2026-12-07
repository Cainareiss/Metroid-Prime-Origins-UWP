#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

extern void native_uwp_startup_log(const char *message);

void platformLog(const logType type, const char *format, va_list va) {
    char message[4096];
    int offset = 0;

    switch (type) {
        case LOG_TYPE_WARNING:
            offset = snprintf(message, sizeof(message), "Warning: ");
            break;
        case LOG_TYPE_ERROR:
            offset = snprintf(message, sizeof(message), "Error: ");
            break;
        case LOG_TYPE_DEBUG:
            offset = snprintf(message, sizeof(message), "Debug: ");
            break;
        default:
            break;
    }

    if (offset < 0 || (size_t)offset >= sizeof(message)) return;
    vsnprintf(message + offset, sizeof(message) - (size_t)offset, format, va);
    // Thousands of startup-only trace lines otherwise reopen the log for each
    // script/surface; retain warnings, room transitions and input diagnostics.
    if (type == LOG_TYPE_NORMAL &&
        (strncmp(message, "Runner: Executing global init script:", 37) == 0 ||
         strncmp(message, "UWPTRACE: glCreateSurface", 25) == 0)) return;
    native_uwp_startup_log(message);
    OutputDebugStringA(message);
}
