/*
 * FRANK OS — PicoCalc keyboard controller (STM32 at I2C1 0x1F)
 *
 * Adapted from CalcIDE / CalcOS (platform/picocalc/keyboard.c, MIT licence).
 * Register numbers are from the ClockworkPi keyboard firmware
 * (picocalc_keyboard/reg.h):
 *   0x05 LCD backlight   0x09 key FIFO   0x0A keyboard backlight
 *   0x0B battery (bit 7 = charging)      0x0E power off
 * Reading a register is: write its number, then read two bytes.  Writing is
 * (reg | 0x80, value).  A STOP is sent between the two halves; the
 * controller does not answer a repeated start reliably.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "pc_kbd.h"
#include "board_config.h"
#include "pico/stdlib.h"
#include "hardware/i2c.h"
#include "hardware/gpio.h"

#define KBD_I2C   PICOCALC_KBD_I2C
#define KBD_ADDR  PICOCALC_KBD_ADDR
#define I2C_TIMEOUT_US 4000

enum { REG_BKL = 0x05, REG_FIF = 0x09, REG_BK2 = 0x0A, REG_BAT = 0x0B, REG_OFF = 0x0E };

#define BATTERY_POLL_MS 5000

static bool kbd_ok;

static volatile int16_t  bat_percent = -1;
static volatile bool     bat_charging;
static uint32_t          bat_next_ms;

static volatile uint8_t  lcd_bl = 0xFF, kbd_bl = 0x00;
static volatile bool     lcd_bl_pending, kbd_bl_pending, poweroff_pending;

static bool cmd_read(uint8_t regno, uint8_t *out, int n)
{
    if (i2c_write_timeout_us(KBD_I2C, KBD_ADDR, &regno, 1, false, I2C_TIMEOUT_US) != 1)
        return false;
    if (i2c_read_timeout_us(KBD_I2C, KBD_ADDR, out, (size_t)n, false, I2C_TIMEOUT_US) != n)
        return false;
    return true;
}

static bool write_reg(uint8_t regno, uint8_t value)
{
    uint8_t b[2] = { (uint8_t)(regno | 0x80), value };
    return i2c_write_timeout_us(KBD_I2C, KBD_ADDR, b, 2, false, I2C_TIMEOUT_US) == 2;
}

bool pc_kbd_init(void)
{
    static bool bus_ready;
    if (!bus_ready) {
        i2c_init(KBD_I2C, PICOCALC_KBD_HZ);
        gpio_set_function(PICOCALC_KBD_SDA, GPIO_FUNC_I2C);
        gpio_set_function(PICOCALC_KBD_SCL, GPIO_FUNC_I2C);
        gpio_pull_up(PICOCALC_KBD_SDA);
        gpio_pull_up(PICOCALC_KBD_SCL);
        bus_ready = true;
    }

    uint8_t b[2];
    kbd_ok = cmd_read(REG_FIF, b, 2);
    if (kbd_ok) {
        /* Drain stale entries */
        int guard = 0;
        uint8_t c, s;
        while (pc_kbd_read(&c, &s) && ++guard < 64) { }
        uint8_t bl[2];
        if (cmd_read(REG_BKL, bl, 2)) lcd_bl = bl[1];
        if (cmd_read(REG_BK2, bl, 2)) kbd_bl = bl[1];
    }
    return kbd_ok;
}

bool pc_kbd_read(uint8_t *code, uint8_t *state)
{
    uint8_t b[2];
    if (!cmd_read(REG_FIF, b, 2)) return false;
    if (b[0] == 0 && b[1] == 0) return false;
    *state = b[0];
    *code  = b[1];
    return true;
}

bool pc_kbd_wait_for_key(uint8_t code, uint32_t timeout_ms)
{
    if (!kbd_ok && !pc_kbd_init()) return false;
    absolute_time_t end = make_timeout_time_ms(timeout_ms);
    while (!time_reached(end)) {
        uint8_t c, s;
        while (pc_kbd_read(&c, &s)) {
            if (c == code && (s == PCK_ST_PRESSED || s == PCK_ST_HOLD))
                return true;
        }
        sleep_ms(5);
    }
    return false;
}

void pc_kbd_service(void)
{
    if (!kbd_ok) return;

    if (lcd_bl_pending) { lcd_bl_pending = false; write_reg(REG_BKL, lcd_bl); }
    if (kbd_bl_pending) { kbd_bl_pending = false; write_reg(REG_BK2, kbd_bl); }
    if (poweroff_pending) { poweroff_pending = false; write_reg(REG_OFF, 6); }

    uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((int32_t)(now - bat_next_ms) >= 0) {
        bat_next_ms = now + BATTERY_POLL_MS;
        uint8_t b[2];
        if (cmd_read(REG_BAT, b, 2)) {
            int pct = b[1] & 0x7F;
            if (pct > 100) pct = 100;
            bat_charging = (b[1] & 0x80) != 0;
            bat_percent  = (int16_t)pct;
        }
    }
}

int pc_kbd_battery_cached(bool *charging)
{
    if (charging) *charging = bat_charging;
    return bat_percent;
}

void pc_kbd_request_lcd_backlight(uint8_t level) { lcd_bl = level; lcd_bl_pending = true; }
void pc_kbd_request_kbd_backlight(uint8_t level) { kbd_bl = level; kbd_bl_pending = true; }
uint8_t pc_kbd_lcd_backlight(void) { return lcd_bl; }
uint8_t pc_kbd_kbd_backlight(void) { return kbd_bl; }
void pc_kbd_request_poweroff(void) { poweroff_pending = true; }
