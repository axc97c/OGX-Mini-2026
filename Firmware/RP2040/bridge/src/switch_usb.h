/* Wired Switch Pro Controller on the Pico's USB port, for waking a docked Switch. Ported from OGX-Mini-2026's
 * SwitchDevice (descriptors, USB init handshake, subcommand replies), without IMU or HD rumble. */
#ifndef BRIDGE_SWITCH_USB_H
#define BRIDGE_SWITCH_USB_H

#include <stdbool.h>
#include <stdint.h>

/* Initialises TinyUSB with the device detached (the dock sees nothing plugged in). */
void switch_usb_init(void);

/* Attach (enumerate as a Pro Controller) or detach. Detaching also returns the pad to neutral. */
void switch_usb_connect(bool on);

/* Sets the 9-byte input state: buttons x3, left stick, right stick. Wakes a suspended host. */
void switch_usb_set_report(const uint8_t report[9]);

/* Call from the main loop: runs TinyUSB and sends input reports. */
void switch_usb_task(void);

/* "off", "on" (attached, not configured), "mounted" or "suspended". */
const char *switch_usb_state(void);

#endif
