/* PS1/PS2 controller protocol (device side). Ported from PicoGamepadConverter (Loc15).
 * https://github.com/Loc15/PicoGamepadConverter
 * Copied from OGX-Mini-2026 (USBDevice/DeviceDriver/PS1PS2/controller_simulator.c) for the RetroAutomation
 * bridge: pins in psxSPI.pio, PIO claimed dynamically, start/stop, rumble counter. GPL-3.0. */

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/gpio.h"
#include "pico/multicore.h"
#include "psxSPI.pio.h"
#include "ps2_device.h"
#include "ps2_rumble.h"


typedef struct {
    uint8_t buttons1;
    uint8_t buttons2;
    uint8_t lx;
    uint8_t ly;
    uint8_t rx;
    uint8_t ry;
    uint8_t l2;
    uint8_t r2;
} PSXInputState;

static volatile PSXInputState s_state = {0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80, 0x00, 0x00};
static volatile uint32_t s_rumble_count;
static bool s_poll_motor, s_motor_was_on, s_running;

/* Diagnostics for `status` (ps2io=): SEL rising edges seen by core 0, restarts that came after SEL had already
 * dropped again (start of the next transaction missed), first bytes 0x01 (pad) vs other (memory card etc.),
 * last command byte, polls answered, and the longest gap between ps2_port_poll calls while running. */
static volatile uint32_t s_edges, s_late, s_hdr, s_other, s_polls, s_gap_max;
static volatile uint8_t s_last_other, s_last_cmd;

#define MODE_DIGITAL        0x41
#define MODE_ANALOG         0x73
#define MODE_ANALOG_PRESSURE 0x79
#define MODE_CONFIG         0xF3

#define CMD_PRES_CONFIG     0x40
#define CMD_POLL_CONFIG_STATUS 0x41
#define CMD_POLL            0x42
#define CMD_CONFIG          0x43
#define CMD_STATUS          0x45
#define CMD_CONST_46        0x46
#define CMD_CONST_47        0x47
#define CMD_CONST_4C        0x4C
#define CMD_ENABLE_RUMBLE   0x4D
#define CMD_POLL_CONFIG     0x4F
#define CMD_ANALOG_SWITCH   0x44

#define UP    0x10
#define RIGHT 0x20
#define DOWN  0x40
#define LEFT  0x80
#define L2    0x01
#define R2    0x02
#define L1    0x04
#define R1    0x08
#define TRI   0x10
#define CIR   0x20
#define X     0x40
#define SQU   0x80

static PIO psx_device_pio;
static uint smCmdReader;
static uint smDatWriter;
static uint offsetCmdReader;
static uint offsetDatWriter;

static volatile PSXInputState *inputState = &s_state;
static void (*core1_function)(void);
static bool poll_mode = false;

static uint8_t mode = MODE_ANALOG;
static bool config = false;
static bool analogLock = false;
static uint8_t motorBytes[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static uint8_t pollConfig[4] = { 0x00, 0x00, 0x00, 0x00 };


static void SEND(uint8_t byte) {
    write_byte_blocking(psx_device_pio, smDatWriter, byte);
}

static uint8_t RECV_CMD(void) {
    return read_byte_blocking(psx_device_pio, smCmdReader);
}

static void initController(void) {
    mode = MODE_ANALOG;   /* default to DualShock (analog) so sticks work from first poll */
    config = false;
    analogLock = false;
    memset(motorBytes, 0xFF, sizeof(motorBytes));
    pollConfig[0] = 0xFF;
    pollConfig[1] = 0xFF;
    pollConfig[2] = 0x03;
    pollConfig[3] = 0x00;
}

/* index = position in the poll reply (0 = 0x5A header); command byte index maps to motorBytes[index - 1]. */
static void processRumble(uint8_t index, uint8_t value) {
    if (index >= 1 && ps2_motor_on(motorBytes, index - 1u, value)) s_poll_motor = true;
}

/* After each poll: count a motor turning on (off -> on), not every poll while it stays on. */
static void countRumble(void) {
    if (s_poll_motor && !s_motor_was_on) s_rumble_count++;
    s_motor_was_on = s_poll_motor;
    s_poll_motor = false;
}

static void processPresConfig(void) {
    if (!config) return;
    uint8_t buf[7] = { 0x5A, 0x00, 0x00, 0x02, 0x00, 0x00, 0x5A };
    for (uint8_t i = 0; i < 7; i++) {
        SEND(buf[i]);
        RECV_CMD();
    }
}

static void processPollConfigStatus(void) {
    if (!config) return;
    uint8_t buf[7] = { 0x5A, (mode == MODE_DIGITAL) ? 0x00 : 0xFF, (mode == MODE_DIGITAL) ? 0x00 : 0xFF, (mode == MODE_DIGITAL) ? 0x00 : 0x03, (mode == MODE_DIGITAL) ? 0x00 : 0x00, 0x00, (mode == MODE_DIGITAL) ? 0x00 : 0x5A };
    for (uint8_t i = 0; i < 7; i++) {
        SEND(buf[i]);
        RECV_CMD();
    }
}

static void processPoll(void) {
    config = false;
    switch (mode) {
    case MODE_DIGITAL: {
        uint8_t buf[3] = { 0x5A, inputState->buttons1, inputState->buttons2 };
        for (uint8_t i = 0; i < 3; i++) {
            SEND(buf[i]);
            processRumble(i, RECV_CMD());
        }
        break;
    }
    case MODE_ANALOG: {
        uint8_t buf[7] = { 0x5A, inputState->buttons1, inputState->buttons2, inputState->rx, inputState->ry, inputState->lx, inputState->ly };
        for (uint8_t i = 0; i < 7; i++) {
            SEND(buf[i]);
            processRumble(i, RECV_CMD());
        }
        break;
    }
    case MODE_ANALOG_PRESSURE: {
        uint8_t buf[19] = {
            0x5A, inputState->buttons1, inputState->buttons2, inputState->rx, inputState->ry, inputState->lx, inputState->ly,
            (inputState->buttons1 & RIGHT) ? 0x00 : 0xFF, (inputState->buttons1 & LEFT) ? 0x00 : 0xFF,
            (inputState->buttons1 & UP) ? 0x00 : 0xFF, (inputState->buttons1 & DOWN) ? 0x00 : 0xFF,
            (inputState->buttons2 & TRI) ? 0x00 : 0xFF, (inputState->buttons2 & CIR) ? 0x00 : 0xFF,
            (inputState->buttons2 & X) ? 0x00 : 0xFF, (inputState->buttons2 & SQU) ? 0x00 : 0xFF,
            (inputState->buttons2 & L1) ? 0x00 : 0xFF, (inputState->buttons2 & R1) ? 0x00 : 0xFF,
            inputState->l2, inputState->r2
        };
        for (uint8_t i = 0; i < 19; i++) {
            SEND(buf[i]);
            processRumble(i, RECV_CMD());
        }
        break;
    }
    default:
        break;
    }
    countRumble();
}

static void processConfig(void) {
    switch (config ? MODE_CONFIG : mode) {
    case MODE_CONFIG:
        for (uint8_t i = 0; i < 7; i++) {
            SEND((i == 0) ? 0x5A : 0x00);
            if (i != 1)
                RECV_CMD();
            else
                config = RECV_CMD();
        }
        break;
    case MODE_DIGITAL: {
        uint8_t buf[3] = { 0x5A, inputState->buttons1, inputState->buttons2 };
        for (uint8_t i = 0; i < 3; i++) {
            SEND(buf[i]);
            if (i != 1)
                RECV_CMD();
            else
                config = RECV_CMD();
        }
        break;
    }
    case MODE_ANALOG: {
        uint8_t buf[7] = { 0x5A, inputState->buttons1, inputState->buttons2, inputState->rx, inputState->ry, inputState->lx, inputState->ly };
        for (uint8_t i = 0; i < 7; i++) {
            SEND(buf[i]);
            if (i != 1)
                RECV_CMD();
            else
                config = RECV_CMD();
        }
        break;
    }
    case MODE_ANALOG_PRESSURE: {
        uint8_t buf[19] = {
            0x5A, inputState->buttons1, inputState->buttons2, inputState->rx, inputState->ry, inputState->lx, inputState->ly,
            (inputState->buttons1 & RIGHT) ? 0x00 : 0xFF, (inputState->buttons1 & LEFT) ? 0x00 : 0xFF,
            (inputState->buttons1 & UP) ? 0x00 : 0xFF, (inputState->buttons1 & DOWN) ? 0x00 : 0xFF,
            (inputState->buttons2 & TRI) ? 0x00 : 0xFF, (inputState->buttons2 & CIR) ? 0x00 : 0xFF,
            (inputState->buttons2 & X) ? 0x00 : 0xFF, (inputState->buttons2 & SQU) ? 0x00 : 0xFF,
            (inputState->buttons2 & L1) ? 0x00 : 0xFF, (inputState->buttons2 & R1) ? 0x00 : 0xFF,
            inputState->l2, inputState->r2
        };
        for (uint8_t i = 0; i < 19; i++) {
            SEND(buf[i]);
            if (i != 1)
                RECV_CMD();
            else
                config = RECV_CMD();
        }
        break;
    }
    default:
        break;
    }
}

static uint8_t detectAnalog(void) {
    if ((pollConfig[0] + pollConfig[1] + pollConfig[2] + pollConfig[3]) > 0)
        return MODE_ANALOG_PRESSURE;
    return MODE_ANALOG;
}

static void processAnalogSwitch(void) {
    if (!config) return;
    for (uint8_t i = 0; i < 7; i++) {
        switch (i) {
        case 0:
            SEND(0x5A);
            RECV_CMD();
            break;
        case 1:
            SEND(0x00);
            mode = (RECV_CMD() == 0x01) ? detectAnalog() : MODE_DIGITAL;
            break;
        case 2:
            SEND(0x00);
            analogLock = (RECV_CMD() == 0x03) ? 1 : 0;
            break;
        default:
            SEND(0x00);
            RECV_CMD();
            break;
        }
    }
}

static void processStatus(void) {
    if (!config) return;
    uint8_t buf[7] = { 0x5A, 0x03, 0x02, (mode == MODE_DIGITAL) ? 0x00 : 0x01, 0x02, 0x01, 0x00 };
    for (uint8_t i = 0; i < 7; i++) {
        SEND(buf[i]);
        RECV_CMD();
    }
}

static void processConst46(void) {
    if (!config) return;
    SEND(0x5A);
    RECV_CMD();
    SEND(0x00);
    uint8_t offset = RECV_CMD();
    uint8_t buf[5] = { 0x00, 0x01, (offset == 0x00) ? 0x02 : 0x01, (offset == 0x00) ? 0x00 : 0x01, 0x0F };
    for (uint8_t i = 0; i < 5; i++) {
        SEND(buf[i]);
        RECV_CMD();
    }
}

static void processConst47(void) {
    if (!config) return;
    uint8_t buf[7] = { 0x5A, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00 };
    for (uint8_t i = 0; i < 7; i++) {
        SEND(buf[i]);
        RECV_CMD();
    }
}

static void processConst4c(void) {
    if (!config) return;
    SEND(0x5A);
    RECV_CMD();
    SEND(0x00);
    uint8_t offset = RECV_CMD();
    uint8_t buf[5] = { 0x00, 0x00, (offset == 0x00) ? 0x04 : 0x07, 0x00, 0x00 };
    for (uint8_t i = 0; i < 5; i++) {
        SEND(buf[i]);
        RECV_CMD();
    }
}

static void processEnableRumble(void) {
    if (!config) return;
    for (uint8_t i = 0; i < 7; i++) {
        if (i == 0) {
            SEND(0x5A);
            RECV_CMD();
        } else {
            SEND(motorBytes[i - 1]);
            motorBytes[i - 1] = RECV_CMD();
        }
    }
}

static void processPollConfig(void) {
    if (!config) return;
    for (int i = 0; i < 7; i++) {
        if (i >= 1 && i <= 4) {
            SEND(0x00);
            pollConfig[i - 1] = RECV_CMD();
        } else {
            SEND((i == 0 || i == 6) ? 0x5A : 0x00);
            RECV_CMD();
        }
    }
    if ((pollConfig[0] + pollConfig[1] + pollConfig[2] + pollConfig[3]) != 0)
        mode = MODE_ANALOG_PRESSURE;
    else
        mode = MODE_ANALOG;
}

static void process_joy_req(void) {
    SEND(config ? MODE_CONFIG : mode);
    uint8_t cmd = RECV_CMD();
    s_last_cmd = cmd;
    switch (cmd) {
    case CMD_POLL:
        processPoll();
        s_polls++;
        break;
    case CMD_CONFIG:
        processConfig();
        break;
    case CMD_STATUS:
        processStatus();
        break;
    case CMD_CONST_46:
        processConst46();
        break;
    case CMD_CONST_47:
        processConst47();
        break;
    case CMD_CONST_4C:
        processConst4c();
        break;
    case CMD_POLL_CONFIG_STATUS:
        processPollConfigStatus();
        break;
    case CMD_ENABLE_RUMBLE:
        processEnableRumble();
        break;
    case CMD_POLL_CONFIG:
        processPollConfig();
        break;
    case CMD_PRES_CONFIG:
        processPresConfig();
        break;
    case CMD_ANALOG_SWITCH:
        processAnalogSwitch();
        break;
    default:
        break;
    }
}

static void __time_critical_func(restart_pio_sm)(void) {
    pio_set_sm_mask_enabled(psx_device_pio, (1u << smCmdReader) | (1u << smDatWriter), false);
    pio_restart_sm_mask(psx_device_pio, (1u << smCmdReader) | (1u << smDatWriter));
    pio_sm_exec(psx_device_pio, smCmdReader, pio_encode_jmp(offsetCmdReader));
    pio_sm_exec(psx_device_pio, smDatWriter, pio_encode_jmp(offsetDatWriter));
    pio_sm_clear_fifos(psx_device_pio, smCmdReader);
    pio_sm_drain_tx_fifo(psx_device_pio, smDatWriter);

    if (poll_mode)
        goto enable_sm;
    multicore_reset_core1();
    if (core1_function)
        core1_function();
enable_sm:
    pio_enable_sm_mask_in_sync(psx_device_pio, (1u << smCmdReader) | (1u << smDatWriter));
}

/* Core 1 is restarted after every transaction (SEL high), so controller state (mode, config, motor map)
 * is initialised once in ps2_port_start, not on every restart as upstream did. */
static void core1_main(void) {
    bool first = true;   /* core 1 restarts per transaction, so the first byte read is the device address */
    while (true) {
        uint8_t b = RECV_CMD();
        if (first) {
            first = false;
            if (b == 0x01) s_hdr++;
            else { s_other++; s_last_other = b; }
        }
        if (b == 0x01) process_joy_req();
    }
}

static void core1_restart(void) { multicore_launch_core1(core1_main); }

static void init_pio(void) {
    const uint pins[] = {PIN_DAT, PIN_CMD, PIN_SEL, PIN_CLK, PIN_ACK};
    for (unsigned i = 0; i < sizeof pins / sizeof pins[0]; i++) {
        gpio_init(pins[i]);
        gpio_disable_pulls(pins[i]);
    }

    /* Wi-Fi already holds one PIO; take a block with room for both programs. */
    pio_claim_free_sm_and_add_program_for_gpio_range(&cmd_reader_program, &psx_device_pio, &smCmdReader,
                                                     &offsetCmdReader, PIN_DAT, PIN_ACK - PIN_DAT + 1, true);
    offsetDatWriter = pio_add_program(psx_device_pio, &dat_writer_program);
    smDatWriter = pio_claim_unused_sm(psx_device_pio, true);

    cmd_reader_program_init(psx_device_pio, smCmdReader, offsetCmdReader);
    dat_writer_program_init(psx_device_pio, smDatWriter, offsetDatWriter);
    pio_enable_sm_mask_in_sync(psx_device_pio, (1u << smCmdReader) | (1u << smDatWriter));
}

void ps2_port_poll(void) {
    static bool last_sel_high = false;
    static uint32_t last_us;
    if (!s_running) { last_us = 0; return; }
    uint32_t now = time_us_32();
    if (last_us && now - last_us > s_gap_max) s_gap_max = now - last_us;
    last_us = now;
    bool sel_high = gpio_get(PIN_SEL);
    if (sel_high && !last_sel_high) {
        s_edges++;
        restart_pio_sm();
        if (!gpio_get(PIN_SEL)) s_late++;
    }
    last_sel_high = sel_high;
}

void ps2_port_counters(char *out, size_t size) {
    snprintf(out, size, "sel:%s,clk:%s,cmd:%s,edges:%lu,late:%lu,hdr:%lu,other:%lu(%02X),last:%02X,polls:%lu,gap:%luus",
             gpio_get(PIN_SEL) ? "hi" : "lo", gpio_get(PIN_CLK) ? "hi" : "lo", gpio_get(PIN_CMD) ? "hi" : "lo",
             (unsigned long)s_edges, (unsigned long)s_late, (unsigned long)s_hdr, (unsigned long)s_other,
             s_last_other, s_last_cmd, (unsigned long)s_polls, (unsigned long)s_gap_max);
}

void ps2_port_set_report(const uint8_t r[6]) {
    s_state.buttons1 = r[0];
    s_state.buttons2 = r[1];
    s_state.rx = r[2];
    s_state.ry = r[3];
    s_state.lx = r[4];
    s_state.ly = r[5];
    s_state.l2 = (r[1] & L2) ? 0x00 : 0xFF;   /* pressure mode: digital L2/R2 as full press */
    s_state.r2 = (r[1] & R2) ? 0x00 : 0xFF;
}

uint32_t ps2_port_rumble_count(void) { return s_rumble_count; }

void ps2_port_start(void) {
    if (s_running) return;
    core1_function = core1_restart;
    init_pio();
    gpio_set_slew_rate(PIN_DAT, GPIO_SLEW_RATE_FAST);
    gpio_set_drive_strength(PIN_DAT, GPIO_DRIVE_STRENGTH_12MA);
    initController();
    s_poll_motor = s_motor_was_on = false;
    multicore_launch_core1(core1_main);
    s_running = true;
}

void ps2_port_stop(void) {
    if (!s_running) return;
    multicore_reset_core1();
    pio_set_sm_mask_enabled(psx_device_pio, (1u << smCmdReader) | (1u << smDatWriter), false);
    pio_remove_program_and_unclaim_sm(&cmd_reader_program, psx_device_pio, smCmdReader, offsetCmdReader);
    pio_remove_program_and_unclaim_sm(&dat_writer_program, psx_device_pio, smDatWriter, offsetDatWriter);
    const uint pins[] = {PIN_DAT, PIN_CMD, PIN_SEL, PIN_CLK, PIN_ACK};
    for (unsigned i = 0; i < sizeof pins / sizeof pins[0]; i++) {
        gpio_init(pins[i]);          /* plain input, no pulls: high-Z */
        gpio_disable_pulls(pins[i]);
    }
    s_running = false;
}
