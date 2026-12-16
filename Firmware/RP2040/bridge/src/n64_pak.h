/* N64 controller-pak bus logic for a virtual rumble pak. Pure C (host-tested). */
#ifndef BRIDGE_N64_PAK_H
#define BRIDGE_N64_PAK_H

#include <stdbool.h>
#include <stdint.h>

/* CRC-8 (poly 0x85) the controller returns after a 32-byte pak read or write. */
uint8_t n64_pak_crc(const uint8_t data[32]);

/* Address from the 16-bit address field of a pak read/write (low 5 bits are its CRC). */
uint16_t n64_pak_address(uint16_t field);

/* Data for a 32-byte read: 0x80 in the 0x8000 bank (rumble pak ID), zeros elsewhere. */
void n64_pak_read(uint16_t address, uint8_t out[32]);

/* True for a write that turns the motor on (nonzero data to 0xC000 and up). */
bool n64_pak_is_rumble_on(uint16_t address, const uint8_t data[32]);

#endif
