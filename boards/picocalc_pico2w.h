/*
 * FRANK OS — ClockworkPi PicoCalc with a Raspberry Pi Pico 2 W.
 *
 * RP2350A (30 GPIOs), 4MB flash, no on-module PSRAM.  The CYW43 radio
 * owns GPIO 23/24/25/29 and the board LED.
 */

// -----------------------------------------------------
// NOTE: THIS HEADER IS ALSO INCLUDED BY ASSEMBLER SO
//       SHOULD ONLY CONSIST OF PREPROCESSOR DIRECTIVES
// -----------------------------------------------------

#ifndef _BOARDS_PICOCALC_PICO2W_H
#define _BOARDS_PICOCALC_PICO2W_H

pico_board_cmake_set(PICO_PLATFORM, rp2350)

#define PICOCALC 1

// --- RP2350 VARIANT ---
#define PICO_RP2350A 1

// --- UART (PicoCalc USB-C serial bridge on GP0/GP1) ---
#ifndef PICO_DEFAULT_UART
#define PICO_DEFAULT_UART 0
#endif
#ifndef PICO_DEFAULT_UART_TX_PIN
#define PICO_DEFAULT_UART_TX_PIN 0
#endif
#ifndef PICO_DEFAULT_UART_RX_PIN
#define PICO_DEFAULT_UART_RX_PIN 1
#endif

// --- FLASH ---
#define PICO_BOOT_STAGE2_CHOOSE_W25Q080 1

#ifndef PICO_FLASH_SPI_CLKDIV
#define PICO_FLASH_SPI_CLKDIV 2
#endif

pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (4 * 1024 * 1024))
#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (4 * 1024 * 1024)
#endif

pico_board_cmake_set_default(PICO_RP2350_A2_SUPPORTED, 1)
#ifndef PICO_RP2350_A2_SUPPORTED
#define PICO_RP2350_A2_SUPPORTED 1
#endif

#endif
