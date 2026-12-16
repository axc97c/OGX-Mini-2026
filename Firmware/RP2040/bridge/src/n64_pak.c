#include "n64_pak.h"

#include <string.h>

/* Same algorithm as libdragon's controller-pak data CRC: shift each bit in MSB first, then 8 zero bits. */
uint8_t n64_pak_crc(const uint8_t data[32]) {
    uint8_t crc = 0;
    for (int i = 0; i <= 32; i++)
        for (int bit = 7; bit >= 0; bit--) {
            uint8_t xor_val = (crc & 0x80) ? 0x85 : 0x00;
            crc = (uint8_t)(crc << 1);
            if (i < 32 && (data[i] >> bit) & 1) crc |= 1;
            crc ^= xor_val;
        }
    return crc;
}

uint16_t n64_pak_address(uint16_t field) { return field & 0xFFE0; }

void n64_pak_read(uint16_t address, uint8_t out[32]) {
    memset(out, (address >= 0x8000 && address < 0xC000) ? 0x80 : 0x00, 32);
}

bool n64_pak_is_rumble_on(uint16_t address, const uint8_t data[32]) {
    return address >= 0xC000 && data[0] != 0;
}
