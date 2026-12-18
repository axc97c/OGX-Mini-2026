/* N64 controller port emulation (port 4): standard pad with a virtual rumble pak, run on core 1. */
#ifndef BRIDGE_N64_PORT_H
#define BRIDGE_N64_PORT_H

#include <stddef.h>
#include <stdint.h>

/* Loads the joybus PIO programs and starts answering the console on core 1. */
void n64_port_start(unsigned data_pin);

/* Stops core 1, unloads the PIO programs and leaves the pin as a plain input (port reads empty). */
void n64_port_stop(void);

/* Sets the 4-byte poll reply (buttons1, buttons2, x, y). Safe to call while running. */
void n64_port_set_report(const uint8_t report[4]);

/* Number of rumble-on writes seen since boot (the patched menu's launch ack). */
uint32_t n64_port_rumble_count(void);

/* Joybus diagnostics since boot, for status: commands seen by type, missed stop bits, replies sent. */
void n64_port_counters(char *out, size_t size);

#endif
