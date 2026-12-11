/*
 * FRANK OS
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://rh1.tech
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Force-included into every FRANK OS translation unit (see CMakeLists.txt).
 *
 * The HDMI build kept its DispHSTX configuration here.  The PicoCalc build
 * drives an SPI LCD instead (src/display.c, drivers/picocalc/lcd.c), so
 * only the board identity is left. */

#ifndef FRANK_CONFIG_H
#define FRANK_CONFIG_H

#define FRANK_BOARD_PICOCALC 1

#endif // FRANK_CONFIG_H
