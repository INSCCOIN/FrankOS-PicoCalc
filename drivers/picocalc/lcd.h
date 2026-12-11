/*
 * FRANK OS — PicoCalc ST7365P / ILI9488 320x320 SPI LCD
 *
 * Adapted from CalcIDE / CalcOS (platform/picocalc/lcd.c, MIT licence).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <stdint.h>

void lcd_init(void);
/* Open a pixel window; CS stays low until lcd_end(). */
void lcd_window(int x, int y, int w, int h);
/* Stream RGB565 pixels into the open window. */
void lcd_write_pixels(const uint16_t *px, int count);
/* Close the transaction (CS high). */
void lcd_end(void);
void lcd_fill(int x, int y, int w, int h, uint16_t color);
/* Re-derive the SPI clock after a system clock change. */
void lcd_reclock(void);
