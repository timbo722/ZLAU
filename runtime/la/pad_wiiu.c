// The GamePad's buttons and sticks, for the game (input.c). The game sees a Pro Controller, whose buttons are where the GamePad has them.
// HOME isn't passed on: it ends the game (main_wiiu.c). While a test presses buttons by itself (LAA_INPUT_SCRIPT) the GamePad is left out.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "input.h"
#include <stdio.h>
#include <stdlib.h>
#include <vpad/input.h>

static uint64_t buttons(uint32_t held) {
    static const struct { uint32_t pad; uint32_t game; } same[] = {
        { VPAD_BUTTON_A, BTN_A }, { VPAD_BUTTON_B, BTN_B }, { VPAD_BUTTON_X, BTN_X }, { VPAD_BUTTON_Y, BTN_Y },
        { VPAD_BUTTON_L, BTN_L }, { VPAD_BUTTON_R, BTN_R }, { VPAD_BUTTON_ZL, BTN_ZL }, { VPAD_BUTTON_ZR, BTN_ZR },
        { VPAD_BUTTON_PLUS, BTN_PLUS }, { VPAD_BUTTON_MINUS, BTN_MINUS }, { VPAD_BUTTON_STICK_L, BTN_LSTICK }, { VPAD_BUTTON_STICK_R, BTN_RSTICK },
        { VPAD_BUTTON_UP, BTN_UP }, { VPAD_BUTTON_DOWN, BTN_DOWN }, { VPAD_BUTTON_LEFT, BTN_LEFT }, { VPAD_BUTTON_RIGHT, BTN_RIGHT },
    };
    uint64_t b = 0;
    for (size_t k = 0; k < sizeof same / sizeof *same; k++) if (held & same[k].pad) b |= same[k].game;
    return b;
}
static int32_t axis(float v) { return v >= 1 ? 32767 : v <= -1 ? -32767 : v == v ? (int32_t)(v * 32767) : 0; }

void pad_read(void) {                                           // by the input thread, 200 times a second
    static int off = -1;
    if (off < 0) { const char *s = getenv("LAA_INPUT_SCRIPT"); off = s && *s; }
    if (off) return;
    VPADStatus at[16];                                          // the newest first
    VPADReadError error = VPAD_READ_SUCCESS;
    int32_t n = VPADRead(VPAD_CHAN_0, at, 16, &error);
    static int tell = -1;                                       // ZLAU_PAD=1: what the GamePad says, in the log
    if (tell < 0) tell = getenv("ZLAU_PAD") && atoi(getenv("ZLAU_PAD"));
    if (tell) {
        static uint32_t reads, good, was_held, told; static int was_error = 99;
        reads++; good += error == VPAD_READ_SUCCESS && n > 0;
        const uint32_t now = error == VPAD_READ_SUCCESS && n > 0 ? at[0].hold : was_held;
        if (told < 400 && (now != was_held || (int)error != was_error)) {
            const InputState g = input_get();
            told++; printf("pad: read %u, %d samples, error %d, held %08x, newly %08x, sticks %d %d %d %d (thousandths); the game had %x\n", (unsigned)reads, (int)n, (int)error, (unsigned)now, n > 0 ? (unsigned)at[0].trigger : 0,
                           (int)(at[0].leftStick.x * 1000), (int)(at[0].leftStick.y * 1000), (int)(at[0].rightStick.x * 1000), (int)(at[0].rightStick.y * 1000), (unsigned)g.buttons);
        }
        was_held = now; was_error = (int)error;
        if (reads % 2000 == 0) printf("pad: %u reads, %u with something\n", (unsigned)reads, (unsigned)good);
    }
    if (error == VPAD_READ_INVALID_CONTROLLER) { input_set(&(InputState){ 0 }); return; }    // out of reach: nothing is held
    if (error != VPAD_READ_SUCCESS || n < 1) return;            // nothing new
    if (n > 16) n = 16;
    uint32_t pressed = 0;
    for (int32_t k = 0; k < n; k++) pressed |= at[k].trigger;
    if (pressed) input_press(buttons(pressed));
    input_set(&(InputState){ buttons(at[0].hold), axis(at[0].leftStick.x), axis(at[0].leftStick.y), axis(at[0].rightStick.x), axis(at[0].rightStick.y) });
}
