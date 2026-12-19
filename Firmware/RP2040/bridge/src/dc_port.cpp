/* Dreamcast port D device. Request loop adapted from OGX-Mini-2026's DreamcastDevice (dreamcast_core1_entry),
 * with replies addressed from the request (port bits included) and a vibration pack as sub-peripheral 1. */
#include "dc_port.h"

#include <cstdio>
#include <cstring>

#include "MapleBus.h"
#include "MaplePacket.hpp"
#include "dreamcast_constants.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"

static constexpr uint32_t PIN_A = 10;               /* SDCKA; SDCKB = 11 */
static constexpr uint32_t FN_VIBRATION = 0x00000100;
static constexpr uint8_t SUB_VIBRATION = 0x01;       /* sub-peripheral 1 address bit */
static constexpr uint8_t MAIN_PERIPHERAL = 0x20;

static MapleBus *s_bus;
static volatile uint32_t s_cond[2];                 /* condition words as OGX stores them (bytes reversed) */
static volatile uint32_t s_rumble_count;
static bool s_running;
/* Diagnostics since boot: good reads, failed reads by reason, unanswered frames, replies sent/refused,
 * and the last frame's command and recipient. */
static volatile uint32_t s_rx, s_crc, s_miss, s_tmo, s_other, s_tx, s_txfail;
static volatile uint8_t s_last_cmd, s_last_to;

/* Device info strings and words, in the word layout OGX's working controller reply uses: each word holds its
 * four wire bytes in reverse order. */
static uint32_t wire_word(const uint8_t *b) {
    return (uint32_t)b[3] | (uint32_t)b[2] << 8 | (uint32_t)b[1] << 16 | (uint32_t)b[0] << 24;
}

static void fill_text(uint32_t *out, const char *text, unsigned bytes, bool region_header) {
    uint8_t buf[64];
    memset(buf, ' ', sizeof buf);
    unsigned i = 0;
    if (region_header) { buf[0] = 0xFF; buf[1] = 0x00; i = 2; }   /* region: all, connector direction */
    memcpy(buf + i, text, strlen(text));
    for (unsigned w = 0; w < bytes / 4; w++) out[w] = wire_word(buf + 4 * w);
}

/* Controller: same 28 words as OGX (function, function data, name, brand, power). */
static void fill_controller_info(uint32_t *out) {
    static const uint8_t dir_name[32] = {
        0x72, 0x44, 0x00, 0xFF, 0x63, 0x6D, 0x61, 0x65, 0x20, 0x74, 0x73, 0x61, 0x74, 0x6E, 0x6F, 0x43,
        0x6C, 0x6C, 0x6F, 0x72, 0x20, 0x20, 0x72, 0x65, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
    };
    memset(out, 0, 28 * 4);
    out[0] = DEVICE_FN_CONTROLLER;
    out[1] = 0x000F06FE;
    memcpy(&out[4], dir_name, 32);
    fill_text(&out[12], "RetroAutomation", 32, false);
    out[27] = 0xAE01F401;
}

/* Vibration pack ("Puru Puru Pack"). Function data and power values unverified against a real pack. */
static void fill_vibration_info(uint32_t *out) {
    memset(out, 0, 28 * 4);
    out[0] = FN_VIBRATION;
    out[1] = 0x00000101;
    fill_text(&out[4], "Puru Puru Pack", 32, true);
    fill_text(&out[12], "Produced By or Under License From SEGA ENTERPRISES,LTD.", 60, false);
    out[27] = 0xC8004006;   /* standby 0x00C8, max 0x0640 (16-bit LE on the wire) */
}

void dc_port_set_report(const uint8_t r[8]) {
    /* OGX's controller_condition_t memory order is [LT, RT, btn hi, btn lo, Y2, X2, Y, X]: each word of our
     * report with its bytes reversed. */
    s_cond[0] = wire_word(r);
    s_cond[1] = wire_word(r + 4);
}

uint32_t dc_port_rumble_count(void) { return s_rumble_count; }

void dc_port_counters(char *out, size_t size) {
    snprintf(out, size, "a:%s,b:%s,rx:%lu,crc:%lu,miss:%lu,tmo:%lu,other:%lu,last:%02X>%02X,tx:%lu,txfail:%lu",
             gpio_get(PIN_A) ? "hi" : "lo", gpio_get(PIN_A + 1) ? "hi" : "lo", (unsigned long)s_rx,
             (unsigned long)s_crc, (unsigned long)s_miss, (unsigned long)s_tmo, (unsigned long)s_other,
             s_last_cmd, s_last_to, (unsigned long)s_tx, (unsigned long)s_txfail);
}

static void core1_main(void) {
    MaplePacket resp;
    resp.payloadByteOrder = MaplePacket::ByteOrder::HOST;

    for (;;) {
        if (!s_bus->startRead(0, MaplePacket::ByteOrder::HOST)) {
            s_bus->processEvents(time_us_64());
            continue;
        }
        /* Wait as long as it takes for the console's next packet. (OGX's loop gave up after ~3 ms, and the
         * packet that then arrived was consumed by the processEvents call above and dropped, so polls ~16 ms
         * apart were never answered.) A read in progress ends by itself on the inter-word timeout. */
        MapleBus::Status st;
        for (;;) {
            st = s_bus->processEvents(time_us_64());
            if (st.phase == MapleBus::Phase::READ_COMPLETE || st.phase == MapleBus::Phase::READ_FAILED) break;
            sleep_us(20);
        }
        if (st.phase != MapleBus::Phase::READ_COMPLETE || !st.readBuffer || st.readBufferLen < 1) {
            if (st.failureReason == MapleBus::FailureReason::CRC_INVALID) s_crc++;
            else if (st.failureReason == MapleBus::FailureReason::TIMEOUT) s_tmo++;
            else s_miss++;
            continue;
        }
        s_rx++;

        uint32_t frame = st.readBuffer[0];
        uint8_t cmd = MaplePacket::Frame::getFrameCommand(frame, st.rxByteOrder);
        uint8_t to = MaplePacket::Frame::getFrameRecipientAddr(frame, st.rxByteOrder);
        uint8_t from = MaplePacket::Frame::getFrameSenderAddr(frame, st.rxByteOrder);
        uint8_t unit = to & 0x3F;
        s_last_cmd = cmd;
        s_last_to = to;

        if (unit == MAIN_PERIPHERAL && cmd == COMMAND_DEVICE_INFO_REQUEST) {
            resp.setFrame(COMMAND_RESPONSE_DEVICE_INFO, from, to | SUB_VIBRATION, 28);
            fill_controller_info(resp.payload);
            resp.payloadCount = 28;
        } else if (unit == MAIN_PERIPHERAL && cmd == COMMAND_GET_CONDITION) {
            resp.setFrame(COMMAND_RESPONSE_DATA_XFER, from, to | SUB_VIBRATION, 3);
            resp.payload[0] = DEVICE_FN_CONTROLLER;
            resp.payload[1] = s_cond[0];
            resp.payload[2] = s_cond[1];
            resp.payloadCount = 3;
        } else if (unit == SUB_VIBRATION && cmd == COMMAND_DEVICE_INFO_REQUEST) {
            resp.setFrame(COMMAND_RESPONSE_DEVICE_INFO, from, to, 28);
            fill_vibration_info(resp.payload);
            resp.payloadCount = 28;
        } else if (unit == SUB_VIBRATION && cmd == COMMAND_SET_CONDITION) {
            if (st.readBufferLen >= 3 && st.readBuffer[1] == FN_VIBRATION && st.readBuffer[2] != 0) s_rumble_count++;
            resp.setFrame(COMMAND_RESPONSE_ACK, from, to, 0);
            resp.payloadCount = 0;
        } else {
            s_other++;
            continue;
        }

        if (!s_bus->write(resp, false)) { s_txfail++; continue; }
        s_tx++;
        uint64_t deadline = time_us_64() + 5000;
        while (time_us_64() < deadline && s_bus->isBusy()) {
            s_bus->processEvents(time_us_64());
            sleep_us(50);
        }
    }
}

void dc_port_start(void) {
    if (s_running) return;
    if (!s_bus) s_bus = new MapleBus(PIN_A, -1, true);   /* PIO programs, DMA and IRQs (on core 0) stay claimed */
    gpio_pull_up(PIN_A);
    gpio_pull_up(PIN_A + 1);
    multicore_launch_core1(core1_main);
    s_running = true;
}

void dc_port_stop(void) {
    if (!s_running) return;
    multicore_reset_core1();
    s_bus->stop();
    s_running = false;
}
