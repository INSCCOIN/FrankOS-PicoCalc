/*
 * FRANK OS — Audio output, PicoCalc PWM backend (DMA ping-pong)
 *
 * Keeps the i2s_* API of the HDMI build's I2S driver so the mixer (snd.c)
 * and apps are unchanged, but drives the PicoCalc speakers instead:
 *
 *   GP26 (left)  = PWM slice 5 channel A
 *   GP27 (right) = PWM slice 5 channel B
 *
 * Both channels live in one PWM compare register (A = bits 15:0,
 * B = bits 31:16), which matches the in-memory layout of a stereo int16
 * frame.  So each buffer is converted in place from signed samples to PWM
 * levels, and one 32-bit DMA write per frame, paced by a DMA timer at the
 * sample rate, updates both speakers.
 *
 * Two DMA channels play buffer 0 and buffer 1 alternately (each chains to
 * the other).  On completion DMA_IRQ_0 refills/re-arms the finished one.
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://rh1.tech
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "audio.h"
#include "board_config.h"

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/dma.h"
#include "hardware/pwm.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "hardware/irq.h"

/*==========================================================================
 * Constants
 *==========================================================================*/

#define AUDIO_DMA_IRQ     DMA_IRQ_0

#define AUDIO_DMA_CH_A    10
#define AUDIO_DMA_CH_B    11

#define DMA_BUFFER_COUNT  2

/* Maximum DMA transfer size in 32-bit words (stereo frames).
 * 1152 accommodates a full MPEG1 Layer 3 frame for direct-write mode. */
#define DMA_BUFFER_MAX_SAMPLES 1152

/* PWM resolution: 10 bits.  At 252 MHz the carrier is ~246 kHz, well
 * above hearing; the speaker amplifier filters it out. */
#define PWM_BITS          10
#define PWM_TOP           ((1u << PWM_BITS) - 1u)
#define PWM_SHIFT         (16 - PWM_BITS)

static uint32_t __attribute__((aligned(4)))
    dma_buffers[DMA_BUFFER_COUNT][DMA_BUFFER_MAX_SAMPLES];

/* Bitmask of buffers the CPU is allowed to write (1 = free) */
static volatile uint32_t dma_buffers_free_mask = 0;

/* Pre-roll: fill both buffers before starting playback */
#define PREROLL_BUFFERS 2
static volatile int preroll_count = 0;

static int  dma_channel_a = -1;
static int  dma_channel_b = -1;
static int  dma_timer = -1;
static uint pwm_slice;
static uint32_t dma_transfer_count;
static uint8_t  cur_volume;

static volatile bool audio_running = false;

static i2s_fill_cb_t fill_callback = NULL;

static void audio_dma_irq_handler(void);

/*==========================================================================
 * Helpers
 *==========================================================================*/

/* Signed stereo frames → PWM compare values (in place). */
static void __not_in_flash_func(convert_to_pwm)(uint32_t *buf, uint32_t frames,
                                                uint8_t volume) {
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t w = buf[i];
        int32_t l = (int16_t)(w & 0xFFFF);
        int32_t r = (int16_t)(w >> 16);
        if (volume) { l >>= volume; r >>= volume; }
        uint32_t lv = (uint32_t)(l + 32768) >> PWM_SHIFT;
        uint32_t rv = (uint32_t)(r + 32768) >> PWM_SHIFT;
        buf[i] = lv | (rv << 16);
    }
}

static void fill_silence(uint32_t *buf, uint32_t frames) {
    uint32_t mid = (PWM_TOP + 1) / 2;
    uint32_t w = mid | (mid << 16);
    for (uint32_t i = 0; i < frames; i++) buf[i] = w;
}

/* Find X/Y (16-bit each) with clk_sys * X / Y closest to `rate`. */
static void dma_timer_pick(uint32_t rate, uint16_t *num, uint16_t *den) {
    uint32_t sys = clock_get_hz(clk_sys);
    uint64_t best_err = UINT64_MAX;
    uint16_t bx = 1, by = 0xFFFF;
    for (uint32_t y = 1; y <= 0xFFFF; y++) {
        uint64_t x = ((uint64_t)rate * y + sys / 2) / sys;
        if (x == 0 || x > 0xFFFF || x > y) continue;
        uint64_t got = (uint64_t)sys * x / y;
        uint64_t err = got > rate ? got - rate : rate - got;
        if (err < best_err) {
            best_err = err; bx = (uint16_t)x; by = (uint16_t)y;
            if (err == 0) break;
        }
    }
    *num = bx;
    *den = by;
}

/*==========================================================================
 * i2s_init — PWM + DMA ping-pong setup
 *==========================================================================*/
void i2s_init(i2s_config_t *config) {
    dma_transfer_count = config->dma_trans_count;
    if (dma_transfer_count == 0) dma_transfer_count = 1;
    if (dma_transfer_count > DMA_BUFFER_MAX_SAMPLES)
        dma_transfer_count = DMA_BUFFER_MAX_SAMPLES;
    config->dma_trans_count = (uint16_t)dma_transfer_count;
    cur_volume = config->volume;

    /* PWM on both speaker pins (same slice) */
    pwm_slice = pwm_gpio_to_slice_num(AUDIO_PWM_PIN_L);
    gpio_set_function(AUDIO_PWM_PIN_L, GPIO_FUNC_PWM);
    gpio_set_function(AUDIO_PWM_PIN_R, GPIO_FUNC_PWM);
    pwm_config pc = pwm_get_default_config();
    pwm_config_set_clkdiv_int(&pc, 1);
    pwm_config_set_wrap(&pc, PWM_TOP);
    pwm_init(pwm_slice, &pc, false);
    pwm_set_both_levels(pwm_slice, (PWM_TOP + 1) / 2, (PWM_TOP + 1) / 2);
    pwm_set_enabled(pwm_slice, true);

    /* DMA pacing timer at the sample rate */
    if (dma_timer < 0) dma_timer = dma_claim_unused_timer(true);
    uint16_t num, den;
    dma_timer_pick(config->sample_freq ? config->sample_freq : 44100, &num, &den);
    dma_timer_set_fraction((uint)dma_timer, num, den);

    fill_silence(dma_buffers[0], DMA_BUFFER_MAX_SAMPLES);
    fill_silence(dma_buffers[1], DMA_BUFFER_MAX_SAMPLES);
    config->dma_buf = (uint16_t *)(void *)dma_buffers[0];

    /* Claim fixed DMA channels (reclaim cleanly after a deinit) */
    dma_channel_abort(AUDIO_DMA_CH_A);
    dma_channel_abort(AUDIO_DMA_CH_B);
    while (dma_channel_is_busy(AUDIO_DMA_CH_A) ||
           dma_channel_is_busy(AUDIO_DMA_CH_B)) {
        tight_loop_contents();
    }
    if (dma_channel_is_claimed(AUDIO_DMA_CH_A)) dma_channel_unclaim(AUDIO_DMA_CH_A);
    if (dma_channel_is_claimed(AUDIO_DMA_CH_B)) dma_channel_unclaim(AUDIO_DMA_CH_B);
    dma_channel_claim(AUDIO_DMA_CH_A);
    dma_channel_claim(AUDIO_DMA_CH_B);
    dma_channel_a = AUDIO_DMA_CH_A;
    dma_channel_b = AUDIO_DMA_CH_B;
    config->dma_channel = (uint8_t)dma_channel_a;

    uint dreq = dma_get_timer_dreq((uint)dma_timer);
    volatile void *dst = &pwm_hw->slice[pwm_slice].cc;

    dma_channel_config cfg_a = dma_channel_get_default_config(dma_channel_a);
    channel_config_set_transfer_data_size(&cfg_a, DMA_SIZE_32);
    channel_config_set_read_increment(&cfg_a, true);
    channel_config_set_write_increment(&cfg_a, false);
    channel_config_set_dreq(&cfg_a, dreq);
    channel_config_set_chain_to(&cfg_a, dma_channel_b);

    dma_channel_config cfg_b = dma_channel_get_default_config(dma_channel_b);
    channel_config_set_transfer_data_size(&cfg_b, DMA_SIZE_32);
    channel_config_set_read_increment(&cfg_b, true);
    channel_config_set_write_increment(&cfg_b, false);
    channel_config_set_dreq(&cfg_b, dreq);
    channel_config_set_chain_to(&cfg_b, dma_channel_a);

    dma_channel_configure(dma_channel_a, &cfg_a, dst,
                          dma_buffers[0], dma_transfer_count, false);
    dma_channel_configure(dma_channel_b, &cfg_b, dst,
                          dma_buffers[1], dma_transfer_count, false);

    irq_set_exclusive_handler(AUDIO_DMA_IRQ, audio_dma_irq_handler);
    irq_set_priority(AUDIO_DMA_IRQ, 0x80);
    irq_set_enabled(AUDIO_DMA_IRQ, true);

    dma_hw->ints0 = (1u << dma_channel_a) | (1u << dma_channel_b);
    dma_channel_set_irq0_enabled(dma_channel_a, true);
    dma_channel_set_irq0_enabled(dma_channel_b, true);

    preroll_count = 0;
    dma_buffers_free_mask = (1u << DMA_BUFFER_COUNT) - 1u;  /* both free */
    audio_running = false;
}

/*==========================================================================
 * i2s_deinit — clean teardown of PWM + DMA resources
 *==========================================================================*/
void i2s_deinit(i2s_config_t *config) {
    (void)config;

    audio_running = false;
    irq_set_enabled(AUDIO_DMA_IRQ, false);

    if (dma_channel_a >= 0) {
        dma_channel_set_irq0_enabled(dma_channel_a, false);
        dma_channel_abort(dma_channel_a);
        dma_hw->ints0 = (1u << dma_channel_a);
        dma_channel_unclaim(dma_channel_a);
        dma_channel_a = -1;
    }
    if (dma_channel_b >= 0) {
        dma_channel_set_irq0_enabled(dma_channel_b, false);
        dma_channel_abort(dma_channel_b);
        dma_hw->ints0 = (1u << dma_channel_b);
        dma_channel_unclaim(dma_channel_b);
        dma_channel_b = -1;
    }

    /* Park the speakers at mid-level (silence) */
    pwm_set_both_levels(pwm_slice, (PWM_TOP + 1) / 2, (PWM_TOP + 1) / 2);

    dma_buffers_free_mask = (1u << DMA_BUFFER_COUNT) - 1u;
    preroll_count = 0;
}

/*==========================================================================
 * Buffer claim / submit (shared by blocking and non-blocking writers)
 *==========================================================================*/
static bool claim_buffer(uint8_t *out_idx) {
    uint32_t irq_state = save_and_disable_interrupts();
    uint32_t free_mask = dma_buffers_free_mask;
    bool ok = false;
    uint8_t idx = 0;

    if (!audio_running) {
        idx = (uint8_t)preroll_count;
        if (idx < DMA_BUFFER_COUNT && (free_mask & (1u << idx))) ok = true;
    } else if (free_mask) {
        idx = (free_mask & 1u) ? 0 : 1;
        ok = true;
    }
    if (ok) dma_buffers_free_mask &= ~(1u << idx);
    restore_interrupts(irq_state);
    *out_idx = idx;
    return ok;
}

static void submit_buffer(i2s_config_t *config, uint8_t buf_index,
                          const int16_t *samples) {
    uint32_t *write_ptr = dma_buffers[buf_index];
    memcpy(write_ptr, samples, dma_transfer_count * sizeof(uint32_t));
    convert_to_pwm(write_ptr, dma_transfer_count, config->volume);
    __dmb();

    if (!audio_running) {
        preroll_count++;
        if (preroll_count >= PREROLL_BUFFERS) {
            dma_channel_start(dma_channel_a);
            audio_running = true;
        }
    }
}

/*==========================================================================
 * i2s_dma_write — fill a free buffer, blocking until one is available
 *==========================================================================*/
void i2s_dma_write(i2s_config_t *config, const int16_t *samples) {
    uint8_t idx;
    while (!claim_buffer(&idx))
        tight_loop_contents();
    submit_buffer(config, idx, samples);
}

/*==========================================================================
 * i2s_dma_write_nb — non-blocking variant (safe to call from ISR context)
 *==========================================================================*/
bool i2s_dma_write_nb(i2s_config_t *config, const int16_t *samples) {
    uint8_t idx;
    if (!claim_buffer(&idx)) return false;
    submit_buffer(config, idx, samples);
    return true;
}

bool i2s_is_buffer_free(void) {
    if (!audio_running)
        return preroll_count < DMA_BUFFER_COUNT;
    return dma_buffers_free_mask != 0;
}

/*==========================================================================
 * Volume helpers
 *==========================================================================*/
void i2s_volume(i2s_config_t *config, uint8_t volume) {
    if (volume > 16) volume = 16;
    config->volume = volume;
    cur_volume = volume;
}

void i2s_increase_volume(i2s_config_t *config) {
    if (config->volume > 0) config->volume--;
    cur_volume = config->volume;
}

void i2s_decrease_volume(i2s_config_t *config) {
    if (config->volume < 16) config->volume++;
    cur_volume = config->volume;
}

/*==========================================================================
 * DMA IRQ handler — refill (callback mode) and re-arm the finished channel
 *==========================================================================*/
static void __not_in_flash_func(rearm)(int ch, int idx) {
    dma_hw->ints0 = (1u << ch);
    if (fill_callback) {
        fill_callback(idx, dma_buffers[idx], dma_transfer_count);
        convert_to_pwm(dma_buffers[idx], dma_transfer_count, cur_volume);
        __dmb();
    } else {
        /* Nothing new queued yet: play silence unless the CPU refills */
        fill_silence(dma_buffers[idx], dma_transfer_count);
        dma_buffers_free_mask |= (1u << idx);
    }
    dma_channel_set_read_addr(ch, dma_buffers[idx], false);
    dma_channel_set_trans_count(ch, dma_transfer_count, false);
}

static void __not_in_flash_func(audio_dma_irq_handler)(void) {
    uint32_t ints = dma_hw->ints0;
    if (dma_channel_a >= 0 && (ints & (1u << dma_channel_a)))
        rearm(dma_channel_a, 0);
    if (dma_channel_b >= 0 && (ints & (1u << dma_channel_b)))
        rearm(dma_channel_b, 1);
}

void i2s_set_fill_callback(i2s_fill_cb_t cb) {
    fill_callback = cb;
}

/*==========================================================================
 * i2s_start — fill both ping-pong buffers via callback and start DMA
 *==========================================================================*/
void i2s_start(void) {
    if (fill_callback) {
        fill_callback(0, dma_buffers[0], dma_transfer_count);
        convert_to_pwm(dma_buffers[0], dma_transfer_count, cur_volume);
        fill_callback(1, dma_buffers[1], dma_transfer_count);
        convert_to_pwm(dma_buffers[1], dma_transfer_count, cur_volume);
        __dmb();
    }
    audio_running = true;
    dma_channel_start(dma_channel_a);
}
