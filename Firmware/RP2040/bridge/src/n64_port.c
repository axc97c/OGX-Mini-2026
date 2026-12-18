#include "n64_port.h"

#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "n64_pak.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include <stdio.h>

#include "joybus.pio.h"

static volatile uint32_t s_report;          /* buttons1 << 24 | buttons2 << 16 | x << 8 | y */
static volatile uint32_t s_rumble_count;
/* Diagnostics for status: commands seen by type, stop bits not found, replies sent, last unknown byte. */
static volatile uint32_t s_cnt_info, s_cnt_poll, s_cnt_pak, s_cnt_other, s_cnt_nostop, s_cnt_tx;
static volatile uint8_t s_last_other;

static PIO s_pio;
static uint s_rx_sm, s_tx_sm, s_rx_offset, s_tx_offset;
static uint s_pin;
static bool s_running;

void n64_port_set_report(const uint8_t r[4]) {
    s_report = (uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3];
}

uint32_t n64_port_rumble_count(void) { return s_rumble_count; }

void n64_port_counters(char *out, size_t size) {
    snprintf(out, size, "info:%lu,poll:%lu,pak:%lu,other:%lu(%02X),nostop:%lu,tx:%lu",
             (unsigned long)s_cnt_info, (unsigned long)s_cnt_poll, (unsigned long)s_cnt_pak,
             (unsigned long)s_cnt_other, s_last_other, (unsigned long)s_cnt_nostop, (unsigned long)s_cnt_tx);
}

/* Waits until the line has been high for idle_us, i.e. between console transactions. */
static void __not_in_flash_func(wait_idle)(uint32_t idle_us) {
    uint32_t since = time_us_32();
    while (time_us_32() - since < idle_us)
        if (!gpio_get(s_pin)) since = time_us_32();
}

static void __not_in_flash_func(rx_restart)(void) {
    pio_sm_set_enabled(s_pio, s_rx_sm, false);
    pio_sm_clear_fifos(s_pio, s_rx_sm);
    pio_sm_restart(s_pio, s_rx_sm);
    pio_sm_exec(s_pio, s_rx_sm, pio_encode_jmp(s_rx_offset));
    pio_sm_set_enabled(s_pio, s_rx_sm, true);
}

/* Next received byte; false if none arrives within timeout_us (0 = wait forever). */
static bool __not_in_flash_func(rx_byte)(uint8_t *out, uint32_t timeout_us) {
    uint32_t start = time_us_32();
    while (pio_sm_is_rx_fifo_empty(s_pio, s_rx_sm))
        if (timeout_us && time_us_32() - start > timeout_us) return false;
    *out = (uint8_t)pio_sm_get(s_pio, s_rx_sm);
    return true;
}

static bool __not_in_flash_func(rx_bytes)(uint8_t *out, int n) {
    for (int i = 0; i < n; i++)
        if (!rx_byte(&out[i], 200)) return false;
    return true;
}

/* The console's stop bit follows its last byte: wait for it to finish before answering. The byte arrives
 * ~2 us into its last bit, when the line may still be low (a 0 bit), so wait for that bit to end first. */
static bool __not_in_flash_func(wait_stop_bit)(void) {
    uint32_t start = time_us_32();
    while (!gpio_get(s_pin))
        if (time_us_32() - start > 10) return false;
    while (gpio_get(s_pin))
        if (time_us_32() - start > 20) return false;
    while (!gpio_get(s_pin))
        if (time_us_32() - start > 30) return false;
    busy_wait_us_32(1);
    return true;
}

static void __not_in_flash_func(tx)(const uint8_t *data, int n) {
    pio_sm_set_enabled(s_pio, s_tx_sm, false);
    pio_sm_clear_fifos(s_pio, s_tx_sm);
    pio_sm_restart(s_pio, s_tx_sm);
    pio_sm_exec(s_pio, s_tx_sm, pio_encode_jmp(s_tx_offset));
    /* Empty the OSR so autopull fetches the bit count fresh. After a restart the OSR may already count as
     * empty, and then a lone `out null` stalls and eats the count word (seen on hardware: line held low).
     * `pull noblock` with the FIFO empty loads X and marks the OSR full, so the `out` never stalls. */
    pio_sm_exec(s_pio, s_tx_sm, pio_encode_pull(false, false));
    pio_sm_exec(s_pio, s_tx_sm, pio_encode_out(pio_null, 32));
    pio_sm_set_enabled(s_pio, s_tx_sm, true);

    pio_sm_put_blocking(s_pio, s_tx_sm, (uint32_t)(n * 8 - 1));
    for (int i = 0; i < n; i += 4) {
        uint32_t w = 0;
        for (int j = 0; j < 4; j++) w |= (uint32_t)(i + j < n ? data[i + j] : 0) << (24 - 8 * j);
        pio_sm_put_blocking(s_pio, s_tx_sm, w);
    }
    while (pio_sm_get_pc(s_pio, s_tx_sm) != s_tx_offset + joybus_tx_offset_done) {}
    s_cnt_tx++;
}

static void __not_in_flash_func(core1_main)(void) {
    uint8_t buf[36];
    for (;;) {
        wait_idle(20);
        rx_restart();
        uint8_t cmd;
        if (!rx_byte(&cmd, 0)) continue;

        switch (cmd) {
        case 0x00: /* info */
        case 0xFF: /* reset + info */
            s_cnt_info++;
            if (!wait_stop_bit()) { s_cnt_nostop++; break; }
            buf[0] = 0x05; buf[1] = 0x00; buf[2] = 0x01;   /* standard controller, pak inserted */
            tx(buf, 3);
            break;
        case 0x01: { /* poll */
            s_cnt_poll++;
            if (!wait_stop_bit()) { s_cnt_nostop++; break; }
            uint32_t r = s_report;
            buf[0] = r >> 24; buf[1] = r >> 16; buf[2] = r >> 8; buf[3] = r;
            tx(buf, 4);
            break;
        }
        case 0x02: { /* pak read: address field -> 32 bytes + CRC */
            s_cnt_pak++;
            if (!rx_bytes(buf, 2) || !wait_stop_bit()) break;
            uint16_t addr = n64_pak_address((uint16_t)(buf[0] << 8 | buf[1]));
            n64_pak_read(addr, buf);
            buf[32] = n64_pak_crc(buf);
            tx(buf, 33);
            break;
        }
        case 0x03: { /* pak write: address field + 32 bytes -> CRC */
            s_cnt_pak++;
            if (!rx_bytes(buf, 34) || !wait_stop_bit()) break;
            uint16_t addr = n64_pak_address((uint16_t)(buf[0] << 8 | buf[1]));
            if (n64_pak_is_rumble_on(addr, &buf[2])) s_rumble_count++;
            uint8_t crc = n64_pak_crc(&buf[2]);
            tx(&crc, 1);
            break;
        }
        default: /* unknown or out of sync: wait for the next idle gap */
            s_cnt_other++;
            s_last_other = cmd;
            break;
        }
    }
}

void n64_port_start(unsigned data_pin) {
    if (s_running) return;
    s_pin = data_pin;
    float div = (float)clock_get_hz(clk_sys) / 8000000.0f;

    /* Wi-Fi already holds one PIO; take whichever block still has room for both programs. */
    pio_claim_free_sm_and_add_program_for_gpio_range(&joybus_tx_program, &s_pio, &s_tx_sm, &s_tx_offset, s_pin, 1, true);
    s_rx_offset = pio_add_program(s_pio, &joybus_rx_program);
    s_rx_sm = pio_claim_unused_sm(s_pio, true);

    gpio_disable_pulls(s_pin);              /* the console provides the pull-up */
    pio_gpio_init(s_pio, s_pin);

    pio_sm_config c = joybus_tx_program_get_default_config(s_tx_offset);
    sm_config_set_sideset_pins(&c, s_pin);
    sm_config_set_out_shift(&c, false, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&c, div);
    pio_sm_set_pins_with_mask(s_pio, s_tx_sm, 0, 1u << s_pin);
    pio_sm_set_consecutive_pindirs(s_pio, s_tx_sm, s_pin, 1, false);
    pio_sm_init(s_pio, s_tx_sm, s_tx_offset, &c);

    c = joybus_rx_program_get_default_config(s_rx_offset);
    sm_config_set_in_pins(&c, s_pin);
    sm_config_set_in_shift(&c, false, true, 8);
    sm_config_set_clkdiv(&c, div);
    pio_sm_init(s_pio, s_rx_sm, s_rx_offset, &c);

    multicore_launch_core1(core1_main);
    s_running = true;
}

void n64_port_stop(void) {
    if (!s_running) return;
    multicore_reset_core1();
    pio_sm_set_enabled(s_pio, s_rx_sm, false);
    pio_sm_set_enabled(s_pio, s_tx_sm, false);
    pio_sm_set_consecutive_pindirs(s_pio, s_tx_sm, s_pin, 1, false);
    pio_remove_program_and_unclaim_sm(&joybus_rx_program, s_pio, s_rx_sm, s_rx_offset);
    pio_remove_program_and_unclaim_sm(&joybus_tx_program, s_pio, s_tx_sm, s_tx_offset);
    gpio_init(s_pin);                       /* plain input, no pulls: high-Z */
    gpio_disable_pulls(s_pin);
    s_running = false;
}
