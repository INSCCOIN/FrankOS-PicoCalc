/*
 * FRANK OS
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://rh1.tech
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#include "hardware/vreg.h"

/*
 * Board Configuration for FRANK OS — ClockworkPi PicoCalc (mainboard v2.0)
 * with a Raspberry Pi Pico 2 W.
 *
 * PicoCalc GPIO layout:
 *   UART0 (USB-C serial): TX=0, RX=1
 *   Keyboard controller:  I2C1 SDA=6, SCL=7 (STM32 at 0x1F; also battery
 *                         and backlights)
 *   LCD (ST7365P 320x320): SPI1 SCK=10, MOSI=11, MISO=12, CS=13, DC=14, RST=15
 *   SD card:              SPI0 MISO=16, CS=17, SCK=18, MOSI=19
 *   Speakers:             PWM L=26, R=27 (PWM slice 5, channels A/B)
 *   CYW43 (Pico 2 W):     23, 24, 25, 29 — not touched by FRANK OS
 *
 * The mainboard PSRAM (GPIO 2-5, 20, 21) is SPI/PIO-attached and cannot be
 * memory-mapped, so FRANK OS runs without PSRAM on the PicoCalc.
 */

#define BOARD_PICOCALC

//=============================================================================
// CPU Speed Defaults
//=============================================================================
#ifndef CPU_CLOCK_MHZ
#define CPU_CLOCK_MHZ 252
#endif

#ifndef CPU_VOLTAGE
#define CPU_VOLTAGE VREG_VOLTAGE_1_20
#endif

//=============================================================================
// Keyboard controller (I2C1)
//=============================================================================
#define PICOCALC_KBD_I2C      i2c1
#define PICOCALC_KBD_SDA      6
#define PICOCALC_KBD_SCL      7
#define PICOCALC_KBD_ADDR     0x1F
#define PICOCALC_KBD_HZ       20000

//=============================================================================
// LCD (SPI1)
//=============================================================================
#define PICOCALC_LCD_SPI      spi1
#define PICOCALC_LCD_SCK      10
#define PICOCALC_LCD_MOSI     11
#define PICOCALC_LCD_MISO     12
#define PICOCALC_LCD_CS       13
#define PICOCALC_LCD_DC       14
#define PICOCALC_LCD_RST      15
#define PICOCALC_LCD_W        320
#define PICOCALC_LCD_H        320

//=============================================================================
// SD Card (SPI0, GPIO 16-19)
//=============================================================================
#define SDCARD_PIN_CLK  18  /* SPI0 SCK */
#define SDCARD_PIN_CMD  19  /* SPI0 TX / MOSI */
#define SDCARD_PIN_D0   16  /* SPI0 RX / MISO */
#define SDCARD_PIN_D3   17  /* SPI0 CSn */

//=============================================================================
// Audio — PWM on GPIO 26 (left) / 27 (right)
//=============================================================================
#define AUDIO_PWM_PIN_L    26
#define AUDIO_PWM_PIN_R    27

//=============================================================================
// ESP-01 Netcard — not wired on the PicoCalc.  The values are kept only so
// that shared code compiles; netcard_init_async() is not called.
//=============================================================================
#define NETCARD_PIN_TX  8
#define NETCARD_PIN_RX  9
#define NETCARD_BAUD    115200

//=============================================================================
// DS3231 Real-Time Clock — not fitted on the PicoCalc.  rtc_init() is not
// called (GPIO 29 belongs to the CYW43 radio on the Pico 2 W).
//=============================================================================
#define RTC_PIN_SCL     3
#define RTC_PIN_SDA     2
#define RTC_I2C_ADDR    0x68   /* DS3231 7-bit address */

#endif // BOARD_CONFIG_H
