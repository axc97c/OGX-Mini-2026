/* PS2 controller port emulation (port 2, DualShock). Adapted from OGX-Mini-2026's PS1PS2 driver, itself from
 * PicoGamepadConverter by Loc15 (https://github.com/Loc15/PicoGamepadConverter), GPL-3.0. */
#ifndef BRIDGE_PS2_DEVICE_H
#define BRIDGE_PS2_DEVICE_H

#include <stddef.h>
#include <stdint.h>

/* Loads the PIO programs and starts answering the console on core 1. */
void ps2_port_start(void);

/* Stops core 1, unloads the PIO programs and leaves the port pins as plain inputs (port reads empty). */
void ps2_port_stop(void);

/* Call often from core 0 while running: restarts the protocol at the end of each transaction (SEL high). */
void ps2_port_poll(void);

/* Sets the 6-byte poll reply: buttons1, buttons2 (active low), RX, RY, LX, LY. */
void ps2_port_set_report(const uint8_t report[6]);

/* Number of times a motor turned on since boot (the patched OPL's launch ack). */
uint32_t ps2_port_rumble_count(void);

/* Writes the ps2io= diagnostics (line levels and transaction counters) for `status`. */
void ps2_port_counters(char *out, size_t size);

#endif
