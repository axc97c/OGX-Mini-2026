/* Firmware update over Wi-Fi into the spare A/B partition. See ota.c. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Listen for uploads on port. on_start runs before the first flash write (stop anything on core 1). */
void ota_init(uint16_t port, void (*on_start)(void));
/* An upload finished: call ota_reboot() from the main loop. */
bool ota_done(void);
/* An upload is being written to flash. */
bool ota_busy(void);
/* Reboot into the partition just written. Doesn't return. */
void ota_reboot(void);
/* Keep this image after an update (Try Before You Buy). Call once the bridge is known good. */
void ota_buy(void);
