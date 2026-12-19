/* Dreamcast controller port emulation (port D): standard controller with a virtual vibration pack, on core 1.
 * Uses OGX-Mini-2026's MapleBus (from DreamPicoPort). */
#ifndef BRIDGE_DC_PORT_H
#define BRIDGE_DC_PORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Starts answering the console on core 1. The Maple bus is set up on first use (core 0) and kept. */
void dc_port_start(void);

/* Stops core 1 and releases the lines (inputs, no pulls). */
void dc_port_stop(void);

/* Sets the 8-byte condition: buttons (16-bit LE, active low), RT, LT, X, Y, X2, Y2. */
void dc_port_set_report(const uint8_t report[8]);

/* Number of vibration commands with a nonzero effect since boot (the patched openMenu's launch ack). */
uint32_t dc_port_rumble_count(void);

/* Maple diagnostics since boot, for status: line levels, reads ok/failed by reason, unanswered frames,
 * last command>recipient, replies sent/refused. */
void dc_port_counters(char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif
