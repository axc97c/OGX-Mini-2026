#include "ps2_rumble.h"

bool ps2_motor_on(const uint8_t map[6], unsigned slot, uint8_t value) {
    if (slot >= 6) return false;
    if (map[slot] == 0x00) return value & 0x01;   /* small motor: on/off bit */
    if (map[slot] == 0x01) return value != 0;     /* large motor: speed */
    return false;
}
