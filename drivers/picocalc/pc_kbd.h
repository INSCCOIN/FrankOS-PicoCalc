/*
 * FRANK OS — PicoCalc keyboard controller (STM32 at I2C1 0x1F)
 *
 * Adapted from CalcIDE / CalcOS (platform/picocalc/keyboard.c, MIT licence).
 * Besides the key FIFO, the controller owns the LCD and keyboard
 * backlights, the battery gauge and the power switch.
 *
 * All functions must be called from one task (FRANK OS: input_task), except
 * the *_cached / *_request helpers, which only touch shared variables.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

/* Key codes reported by the controller (picocalc_keyboard/keyboard.h).
 * Printable characters arrive as ASCII with Shift already applied. */
#define PCK_ALT        0xA1
#define PCK_LSHIFT     0xA2
#define PCK_RSHIFT     0xA3
#define PCK_SYM        0xA4
#define PCK_CTRL       0xA5
#define PCK_ESC        0xB1
#define PCK_LEFT       0xB4
#define PCK_UP         0xB5
#define PCK_DOWN       0xB6
#define PCK_RIGHT      0xB7
#define PCK_CAPS       0xC1
#define PCK_BREAK      0xD0
#define PCK_INSERT     0xD1
#define PCK_HOME       0xD2
#define PCK_DEL        0xD4
#define PCK_END        0xD5
#define PCK_PGUP       0xD6
#define PCK_PGDN       0xD7
#define PCK_F1         0x81   /* F1..F10 = 0x81..0x8A */
#define PCK_F10        0x8A
#define PCK_BACKSPACE  0x08
#define PCK_TAB        0x09
#define PCK_ENTER      0x0A

/* Key states in the FIFO */
#define PCK_ST_IDLE     0
#define PCK_ST_PRESSED  1
#define PCK_ST_HOLD     2
#define PCK_ST_RELEASED 3

/* Initialise I2C1 and drain the FIFO.  Returns false if the controller
 * does not answer. */
bool pc_kbd_init(void);

/* Read one FIFO entry.  Returns false when the FIFO is empty. */
bool pc_kbd_read(uint8_t *code, uint8_t *state);

/* Wait up to timeout_ms for `code` to be pressed or held.  For boot-time
 * checks, before the scheduler runs. */
bool pc_kbd_wait_for_key(uint8_t code, uint32_t timeout_ms);

/* Housekeeping: applies pending backlight writes and refreshes the battery
 * reading every few seconds.  Call from the input task. */
void pc_kbd_service(void);

/* Battery: percent (0..100) or -1 if unknown; charging flag. */
int  pc_kbd_battery_cached(bool *charging);

/* Backlights, 0..255.  Applied on the next pc_kbd_service(). */
void    pc_kbd_request_lcd_backlight(uint8_t level);
void    pc_kbd_request_kbd_backlight(uint8_t level);
uint8_t pc_kbd_lcd_backlight(void);
uint8_t pc_kbd_kbd_backlight(void);

/* Ask the controller to cut power (it waits a few seconds first). */
void pc_kbd_request_poweroff(void);
