/* Text command parser for the bridge's TCP interface. Pure C, no Pico dependencies (host-tested). */
#ifndef BRIDGE_COMMAND_H
#define BRIDGE_COMMAND_H

#include <stdbool.h>
#include <stdint.h>

#define COMMAND_DEFAULT_MS  100u    /* press/raw duration when ms= is omitted */
#define COMMAND_MAX_MS      60000u  /* every press auto-releases within this */
#define COMMAND_MAX_PULSE_MS 2000u
#define COMMAND_OPTO_LANES  8u
#define COMMAND_REPORT_MAX  9u

typedef enum { CON_N64, CON_PS2, CON_DC, CON_SWITCH, CON_COUNT } console_t;
typedef enum { CMD_PING, CMD_STATUS, CMD_PRESS, CMD_RAW, CMD_RELEASE, CMD_PULSE, CMD_USB } cmd_kind_t;

typedef struct {
    cmd_kind_t kind;
    console_t console;                    /* press, raw, release */
    uint8_t report[COMMAND_REPORT_MAX];   /* press, raw: the console's poll reply bytes (wire order) */
    uint8_t report_len;
    uint32_t ms;                          /* press, raw, pulse */
    uint8_t lane;                         /* pulse: 1..8 */
    bool usb_on;                          /* usb */
} command_t;

/* Parses one line (trailing \r/\n allowed). Returns NULL on success, else a short error message. */
const char *command_parse(const char *line, command_t *out);

/* Lowercase console name ("n64", "ps2", "dc", "switch"). */
const char *command_console_name(console_t c);

#endif
