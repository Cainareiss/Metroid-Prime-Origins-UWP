#ifndef NATIVE_UWP_GAMEPAD_H
#define NATIVE_UWP_GAMEPAD_H

#include <stdint.h>

typedef struct NativeUwpGamepadReading {
    uint32_t buttons;
    float left_x, left_y, right_x, right_y;
    float left_trigger, right_trigger;
} NativeUwpGamepadReading;

#ifdef __cplusplus
extern "C" {
#endif
int native_uwp_poll_gamepads(NativeUwpGamepadReading *readings, int capacity);
int native_uwp_set_gamepad_vibration(int index, float left, float right);
void native_uwp_request_gamepad_vibration(float strength, float pan, int durationFrames);
#ifdef __cplusplus
}
#endif
#endif
