#ifndef REVAMPED_INPUT_H
#define REVAMPED_INPUT_H

#include "runner_keyboard.h"
#include "runner_gamepad.h"

// A single immutable sample is published to GML for the whole game frame.
// ReVamped calls scrControls from several instances and Draw as well as Step;
// none of those readers may consume an edge or retain an old verb value.
enum ReVampedAction {
    CV_LEFT = 1 << 0, CV_RIGHT = 1 << 1,
    CV_UP = 1 << 2, CV_DOWN = 1 << 3,
    CV_ATTACK = 1 << 4, CV_JUMP = 1 << 5,
    CV_SUBWEAPON = 1 << 6, CV_DASH = 1 << 7,
    CV_SWAP = 1 << 8, CV_AIM = 1 << 9,
    CV_ACCEPT = 1 << 10, CV_CANCEL = 1 << 11,
    CV_PAUSE = 1 << 12, CV_MAP = 1 << 13
};

typedef struct ReVampedInput {
    int held;
    int pressed;
    int released;
} ReVampedInput;

static inline void ReVampedInput_key(const RunnerKeyboardState* kb, int key,
                                    int action, int* held, int* taps) {
    if (kb->keyDown[key]) *held |= action;
    // Preserve a complete down/up pair received between two game frames.
    if (kb->keyPressed[key] && !kb->keyDown[key]) *taps |= action;
}

static inline void ReVampedInput_update(ReVampedInput* state,
                                        const RunnerKeyboardState* kb,
                                        const RunnerGamepadState* pads) {
    int held = 0;
    int taps = 0;
    ReVampedInput_key(kb, VK_LEFT, CV_LEFT, &held, &taps);
    ReVampedInput_key(kb, 'A', CV_LEFT, &held, &taps);
    ReVampedInput_key(kb, VK_RIGHT, CV_RIGHT, &held, &taps);
    ReVampedInput_key(kb, 'D', CV_RIGHT, &held, &taps);
    ReVampedInput_key(kb, VK_UP, CV_UP, &held, &taps);
    ReVampedInput_key(kb, 'W', CV_UP, &held, &taps);
    ReVampedInput_key(kb, VK_DOWN, CV_DOWN, &held, &taps);
    ReVampedInput_key(kb, 'S', CV_DOWN, &held, &taps);
    ReVampedInput_key(kb, VK_ENTER, CV_ATTACK | CV_ACCEPT, &held, &taps);
    ReVampedInput_key(kb, 'Z', CV_ATTACK, &held, &taps);
    ReVampedInput_key(kb, VK_SPACE, CV_JUMP | CV_ACCEPT, &held, &taps);
    ReVampedInput_key(kb, VK_RSHIFT, CV_SUBWEAPON, &held, &taps);
    ReVampedInput_key(kb, 'C', CV_SUBWEAPON, &held, &taps);
    ReVampedInput_key(kb, VK_CONTROL, CV_DASH, &held, &taps);
    ReVampedInput_key(kb, 'E', CV_SWAP, &held, &taps);
    ReVampedInput_key(kb, VK_LSHIFT, CV_AIM, &held, &taps);
    ReVampedInput_key(kb, VK_BACKSPACE, CV_CANCEL, &held, &taps);
    ReVampedInput_key(kb, VK_ESCAPE, CV_PAUSE, &held, &taps);
    ReVampedInput_key(kb, VK_TAB, CV_MAP, &held, &taps);

    // Use the first connected pad, matching this single-player game. Read SDL's
    // normalized axes directly: negative X = left, negative Y = up.
    for (int i = 0; i < MAX_GAMEPADS; ++i) {
        const GamepadSlot* pad = &pads->slots[i];
        if (!pad->connected) continue;
        static const int actions[GP_BUTTON_COUNT] = {
            CV_JUMP | CV_ACCEPT, CV_SUBWEAPON | CV_CANCEL, CV_ATTACK, CV_SWAP,
            CV_AIM, CV_DASH, 0, 0, CV_MAP, CV_PAUSE, 0, 0,
            CV_UP, CV_DOWN, CV_LEFT, CV_RIGHT, 0
        };
        for (int b = 0; b < GP_BUTTON_COUNT; ++b) {
            if (pad->buttonDown[b]) held |= actions[b];
            if (pad->buttonPressed[b] && !pad->buttonDown[b]) taps |= actions[b];
        }
        if (pad->axisValue[0] < -0.35f) held |= CV_LEFT;
        if (pad->axisValue[0] >  0.35f) held |= CV_RIGHT;
        if (pad->axisValue[1] < -0.35f) held |= CV_UP;
        if (pad->axisValue[1] >  0.35f) held |= CV_DOWN;
        break;
    }
    if ((held & (CV_LEFT | CV_RIGHT)) == (CV_LEFT | CV_RIGHT))
        held &= ~(CV_LEFT | CV_RIGHT);
    if ((held & (CV_UP | CV_DOWN)) == (CV_UP | CV_DOWN))
        held &= ~(CV_UP | CV_DOWN);

    // Aliases are one action: pressing D while Right is already held must not
    // create another menu tap, and releasing either must not release the other.
    taps &= ~held;
    state->pressed = (held & ~state->held) | taps;
    state->released = (state->held & ~held) | taps;
    state->held = held;
}

#endif
