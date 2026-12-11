/*
 * FRANK OS — PicoCalc ST7365P / ILI9488 320x320 SPI LCD
 *
 * Adapted from CalcIDE / CalcOS (platform/picocalc/lcd.c, MIT licence).
 * The two rules that make this panel work at all:
 *
 *  1. Chip select stays LOW across a whole transaction (a command and its
 *     parameters; the window registers and the pixels that follow).
 *  2. Pixels go out with blocking SPI.
 *
 * The register sequence matches the ClockworkPi reference drivers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "lcd.h"
#include "board_config.h"
#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "hardware/gpio.h"
#include "hardware/clocks.h"

#define LCD_SPI   PICOCALC_LCD_SPI
#define LCD_SCK   PICOCALC_LCD_SCK
#define LCD_TX    PICOCALC_LCD_MOSI
#define LCD_RX    PICOCALC_LCD_MISO
#define LCD_CS    PICOCALC_LCD_CS
#define LCD_DC    PICOCALC_LCD_DC
#define LCD_RST   PICOCALC_LCD_RST
#define LCD_W     PICOCALC_LCD_W
#define LCD_H     PICOCALC_LCD_H

/* Memory access control: BGR, column order as on the ClockworkPi
 * reference firmware.  Display inversion is on for this panel. */
#define LCD_MADCTL  0x48
#define LCD_INVERT  1
#define LCD_MAX_HZ  62500000u

static uint32_t lcd_hz(void)
{
    uint32_t hz = clock_get_hz(clk_peri) / 2u;
    if (hz > LCD_MAX_HZ) hz = LCD_MAX_HZ;
    return hz;
}

static inline void cs_lo(void) { gpio_put(LCD_CS, 0); }
static inline void cs_hi(void) { gpio_put(LCD_CS, 1); }

static void wr_cmd(uint8_t c)
{
    gpio_put(LCD_DC, 0);
    spi_write_blocking(LCD_SPI, &c, 1);
}

static void wr_dat(const uint8_t *d, size_t n)
{
    if (!n) return;
    gpio_put(LCD_DC, 1);
    spi_write_blocking(LCD_SPI, d, n);
}

static void reg(uint8_t c, const uint8_t *d, size_t n)
{
    wr_cmd(c);
    wr_dat(d, n);
}

#define REG(c, ...) do { static const uint8_t _d[] = { __VA_ARGS__ }; reg((c), _d, sizeof _d); } while (0)

void lcd_window(int x, int y, int w, int h)
{
    uint8_t b[4];
    int x1 = x + w - 1, y1 = y + h - 1;
    cs_lo();
    b[0] = (uint8_t)(x >> 8);  b[1] = (uint8_t)x;
    b[2] = (uint8_t)(x1 >> 8); b[3] = (uint8_t)x1;
    reg(0x2A, b, 4);
    b[0] = (uint8_t)(y >> 8);  b[1] = (uint8_t)y;
    b[2] = (uint8_t)(y1 >> 8); b[3] = (uint8_t)y1;
    reg(0x2B, b, 4);
    wr_cmd(0x2C);
    /* Pixels follow as 16-bit SPI frames */
    gpio_put(LCD_DC, 1);
    spi_set_format(LCD_SPI, 16, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
}

void lcd_write_pixels(const uint16_t *px, int count)
{
    if (count > 0)
        spi_write16_blocking(LCD_SPI, px, (size_t)count);
}

void lcd_end(void)
{
    /* Wait for the last frame to leave the shifter before raising CS */
    while (spi_is_busy(LCD_SPI)) tight_loop_contents();
    spi_set_format(LCD_SPI, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    cs_hi();
}

void lcd_fill(int x, int y, int w, int h, uint16_t color)
{
    static uint16_t buf[LCD_W];
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w <= 0 || h <= 0) return;
    for (int i = 0; i < w; i++) buf[i] = color;
    lcd_window(x, y, w, h);
    for (int row = 0; row < h; row++) lcd_write_pixels(buf, w);
    lcd_end();
}

void lcd_reclock(void) { spi_set_baudrate(LCD_SPI, lcd_hz()); }

void lcd_init(void)
{
    uint8_t madctl = LCD_MADCTL;
    uint8_t pixfmt = 0x55;   /* 16 bits per pixel */

    spi_init(LCD_SPI, lcd_hz());
    spi_set_format(LCD_SPI, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(LCD_SCK, GPIO_FUNC_SPI);
    gpio_set_function(LCD_TX, GPIO_FUNC_SPI);
    gpio_set_function(LCD_RX, GPIO_FUNC_SPI);
    gpio_init(LCD_CS);  gpio_set_dir(LCD_CS, GPIO_OUT);
    gpio_init(LCD_DC);  gpio_set_dir(LCD_DC, GPIO_OUT);
    gpio_init(LCD_RST); gpio_set_dir(LCD_RST, GPIO_OUT);
    cs_hi();
    gpio_put(LCD_DC, 0);

    gpio_put(LCD_RST, 1); sleep_ms(10);
    gpio_put(LCD_RST, 0); sleep_ms(10);
    gpio_put(LCD_RST, 1); sleep_ms(150);

    cs_lo();
    REG(0xE0, 0x00, 0x03, 0x09, 0x08, 0x16, 0x0A, 0x3F, 0x78, 0x4C, 0x09, 0x0A, 0x08, 0x16, 0x1A, 0x0F);
    REG(0xE1, 0x00, 0x16, 0x19, 0x03, 0x0F, 0x05, 0x32, 0x45, 0x46, 0x04, 0x0E, 0x0D, 0x35, 0x37, 0x0F);
    REG(0xC0, 0x17, 0x15);             /* power control 1   */
    REG(0xC1, 0x41);                   /* power control 2   */
    REG(0xC5, 0x00, 0x12, 0x80);       /* VCOM              */
    reg(0x36, &madctl, 1);             /* memory access     */
    reg(0x3A, &pixfmt, 1);             /* pixel format      */
    REG(0xB0, 0x00);                   /* interface mode    */
    REG(0xB1, 0xA0);                   /* frame rate        */
    wr_cmd(LCD_INVERT ? 0x21 : 0x20);  /* inversion         */
    REG(0xB4, 0x02);
    REG(0xB6, 0x02, 0x02, 0x3B);       /* display function  */
    REG(0xB7, 0xC6);
    REG(0xE9, 0x00);
    REG(0xF7, 0xA9, 0x51, 0x2C, 0x82);
    wr_cmd(0x11);                      /* sleep out         */
    cs_hi();
    sleep_ms(120);
    cs_lo();
    wr_cmd(0x29);                      /* display on        */
    cs_hi();
    sleep_ms(20);
}
