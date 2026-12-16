/* PS2 DualShock motor detection from the 0x4D actuator map. Pure C (host-tested). */
#ifndef BRIDGE_PS2_RUMBLE_H
#define BRIDGE_PS2_RUMBLE_H

#include <stdbool.h>
#include <stdint.h>

/* True if poll command byte `slot` (0 = first byte after the 0x5A header) turns a motor on, given the map
 * the console set with command 0x4D (0x00 = small motor, 0x01 = large motor, 0xFF = unused). */
bool ps2_motor_on(const uint8_t map[6], unsigned slot, uint8_t value);

#endif
