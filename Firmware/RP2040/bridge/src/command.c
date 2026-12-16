#include "command.h"

#include <ctype.h>
#include <stdbool.h>
#include <string.h>

typedef struct { const char *name; uint8_t byte; uint8_t mask; } button_t;
/* An axis is one byte (value + offset), or for the Switch one 12-bit half (pack12 = 1 low/x, 2 high/y) of a
 * 3-byte stick starting at `byte`, stored as 0x800 + value * 16. */
typedef struct { const char *name; uint8_t byte; int min, max, offset; uint8_t pack12; } axis_t;

typedef struct {
    const char *name;
    uint8_t len;
    uint8_t neutral[COMMAND_REPORT_MAX];
    bool active_low;            /* buttons clear their bit when pressed */
    const button_t *buttons;
    const axis_t *axes;
} pad_t;

/* N64 poll reply: A B Z Start Du Dd Dl Dr | Rst - L R Cu Cd Cl Cr | X | Y (signed). Start is listed but
 * L+R+Start recalibrates, so the launch frame avoids it. */
static const button_t n64_buttons[] = {
    {"a", 0, 0x80}, {"b", 0, 0x40}, {"z", 0, 0x20}, {"start", 0, 0x10},
    {"du", 0, 0x08}, {"dd", 0, 0x04}, {"dl", 0, 0x02}, {"dr", 0, 0x01},
    {"l", 1, 0x20}, {"r", 1, 0x10}, {"cu", 1, 0x08}, {"cd", 1, 0x04}, {"cl", 1, 0x02}, {"cr", 1, 0x01},
    {0},
};
static const axis_t n64_axes[] = { {"x", 2, -128, 127, 0, 0}, {"y", 3, -128, 127, 0, 0}, {0} };

/* PS2 DualShock 0x42 poll reply data: Select L3 R3 Start Up Right Down Left | L2 R2 L1 R1 Tri Cir Cross Sq
 * (bit 0 first, active low) | RX RY LX LY (0x80 = centre). */
static const button_t ps2_buttons[] = {
    {"select", 0, 0x01}, {"l3", 0, 0x02}, {"r3", 0, 0x04}, {"start", 0, 0x08},
    {"up", 0, 0x10}, {"right", 0, 0x20}, {"down", 0, 0x40}, {"left", 0, 0x80},
    {"l2", 1, 0x01}, {"r2", 1, 0x02}, {"l1", 1, 0x04}, {"r1", 1, 0x08},
    {"triangle", 1, 0x10}, {"circle", 1, 0x20}, {"cross", 1, 0x40}, {"square", 1, 0x80},
    {0},
};
static const axis_t ps2_axes[] = {
    {"rx", 2, -128, 127, 128, 0}, {"ry", 3, -128, 127, 128, 0}, {"lx", 4, -128, 127, 128, 0}, {"ly", 5, -128, 127, 128, 0}, {0},
};

/* Dreamcast controller condition: buttons (16-bit little endian, active low: C B A Start Up Down Left Right
 * | Z Y X D ...), RT, LT, X, Y, X2, Y2 (0x80 = centre). */
static const button_t dc_buttons[] = {
    {"c", 0, 0x01}, {"b", 0, 0x02}, {"a", 0, 0x04}, {"start", 0, 0x08},
    {"up", 0, 0x10}, {"down", 0, 0x20}, {"left", 0, 0x40}, {"right", 0, 0x80},
    {"z", 1, 0x01}, {"y", 1, 0x02}, {"x", 1, 0x04}, {"d", 1, 0x08},
    {0},
};
static const axis_t dc_axes[] = {
    {"rt", 2, 0, 255, 0, 0}, {"lt", 3, 0, 255, 0, 0},
    {"x", 4, -128, 127, 128, 0}, {"y", 5, -128, 127, 128, 0}, {"x2", 6, -128, 127, 128, 0}, {"y2", 7, -128, 127, 128, 0}, {0},
};

/* Switch Pro Controller input report (after timer and battery bytes): Y X B A - - R ZR | Minus Plus R3 L3
 * Home Capture | Down Up Right Left - - L ZL | left stick | right stick. */
static const button_t switch_buttons[] = {
    {"y", 0, 0x01}, {"x", 0, 0x02}, {"b", 0, 0x04}, {"a", 0, 0x08}, {"r", 0, 0x40}, {"zr", 0, 0x80},
    {"minus", 1, 0x01}, {"plus", 1, 0x02}, {"r3", 1, 0x04}, {"l3", 1, 0x08}, {"home", 1, 0x10}, {"capture", 1, 0x20},
    {"down", 2, 0x01}, {"up", 2, 0x02}, {"right", 2, 0x04}, {"left", 2, 0x08}, {"l", 2, 0x40}, {"zl", 2, 0x80},
    {0},
};
static const axis_t switch_axes[] = {
    {"lx", 3, -128, 127, 0, 1}, {"ly", 3, -128, 127, 0, 2}, {"rx", 6, -128, 127, 0, 1}, {"ry", 6, -128, 127, 0, 2}, {0},
};

static const pad_t pads[CON_COUNT] = {
    [CON_N64] = {"n64", 4, {0, 0, 0, 0}, false, n64_buttons, n64_axes},
    [CON_PS2] = {"ps2", 6, {0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80}, true, ps2_buttons, ps2_axes},
    [CON_DC] = {"dc", 8, {0xFF, 0xFF, 0x00, 0x00, 0x80, 0x80, 0x80, 0x80}, true, dc_buttons, dc_axes},
    [CON_SWITCH] = {"switch", 9, {0, 0, 0, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80}, false, switch_buttons, switch_axes},
};

const char *command_console_name(console_t c) { return c < CON_COUNT ? pads[c].name : "?"; }

static bool eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    return *a == *b;
}

/* Strict decimal integer (optional '-'), no trailing characters. */
static bool parse_int(const char *s, long *out) {
    bool neg = *s == '-';
    if (neg) s++;
    if (!*s) return false;
    long v = 0;
    for (; *s; s++) {
        if (!isdigit((unsigned char)*s) || v > 1000000) return false;
        v = v * 10 + (*s - '0');
    }
    *out = neg ? -v : v;
    return true;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)tolower((unsigned char)c);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

static const char *parse_console(const char *tok, console_t *out) {
    if (!tok) return "missing console";
    for (int c = 0; c < CON_COUNT; c++)
        if (eq(tok, pads[c].name)) { *out = (console_t)c; return NULL; }
    return "unknown console";
}

static const char *parse_ms(const char *value, uint32_t max, uint32_t *out) {
    long v;
    if (!parse_int(value, &v) || v < 1 || v > (long)max) return "bad ms";
    *out = (uint32_t)v;
    return NULL;
}

/* One press argument: a button name, an axis "name=value" or "ms=N". */
static const char *press_arg(const pad_t *pad, char *tok, command_t *out) {
    char *eqs = strchr(tok, '=');
    if (!eqs) {
        for (const button_t *b = pad->buttons; b->name; b++)
            if (eq(tok, b->name)) {
                if (pad->active_low) out->report[b->byte] &= (uint8_t)~b->mask;
                else out->report[b->byte] |= b->mask;
                return NULL;
            }
        return "unknown button";
    }
    *eqs = '\0';
    if (eq(tok, "ms")) return parse_ms(eqs + 1, COMMAND_MAX_MS, &out->ms);
    for (const axis_t *a = pad->axes; a->name; a++)
        if (eq(tok, a->name)) {
            long v;
            if (!parse_int(eqs + 1, &v) || v < a->min || v > a->max) return "axis out of range";
            uint8_t *b = &out->report[a->byte];
            unsigned v12 = (unsigned)(0x800 + v * 16);
            if (a->pack12 == 1) { b[0] = (uint8_t)v12; b[1] = (uint8_t)((b[1] & 0xF0) | (v12 >> 8)); }
            else if (a->pack12 == 2) { b[1] = (uint8_t)((b[1] & 0x0F) | (v12 & 0x0F) << 4); b[2] = (uint8_t)(v12 >> 4); }
            else *b = (uint8_t)(v + a->offset);
            return NULL;
        }
    return "unknown axis";
}

static const char *parse_raw(const pad_t *pad, const char *hex, command_t *out) {
    if (!hex || strlen(hex) != pad->len * 2u) return "raw needs one hex byte per report byte";
    for (unsigned i = 0; i < pad->len; i++) {
        int hi = hex_digit(hex[2 * i]), lo = hex_digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return "bad hex";
        out->report[i] = (uint8_t)(hi << 4 | lo);
    }
    return NULL;
}

const char *command_parse(const char *line, command_t *out) {
    char buf[256];
    char *tok[24];
    int n = 0;

    memset(out, 0, sizeof *out);
    if (strlen(line) >= sizeof buf) return "line too long";
    strcpy(buf, line);
    for (char *p = strtok(buf, " \t\r\n"); p; p = strtok(NULL, " \t\r\n")) {
        if (n == (int)(sizeof tok / sizeof tok[0])) return "too many arguments";
        tok[n++] = p;
    }
    if (n == 0) return "empty command";

    if (eq(tok[0], "ping") && n == 1) { out->kind = CMD_PING; return NULL; }
    if (eq(tok[0], "status") && n == 1) { out->kind = CMD_STATUS; return NULL; }

    if (eq(tok[0], "release")) {
        out->kind = CMD_RELEASE;
        if (n != 2) return "usage: release <console>";
        return parse_console(tok[1], &out->console);
    }

    if (eq(tok[0], "usb")) {
        out->kind = CMD_USB;
        if (n != 2 || (!eq(tok[1], "on") && !eq(tok[1], "off"))) return "usage: usb on|off";
        out->usb_on = eq(tok[1], "on");
        return NULL;
    }

    if (eq(tok[0], "pulse")) {
        long lane;
        out->kind = CMD_PULSE;
        if (n != 3) return "usage: pulse <lane 1-8> <ms>";
        if (!parse_int(tok[1], &lane) || lane < 1 || lane > (long)COMMAND_OPTO_LANES) return "bad lane";
        out->lane = (uint8_t)lane;
        return parse_ms(tok[2], COMMAND_MAX_PULSE_MS, &out->ms);
    }

    if (eq(tok[0], "press") || eq(tok[0], "raw")) {
        bool raw = eq(tok[0], "raw");
        out->kind = raw ? CMD_RAW : CMD_PRESS;
        const char *err = parse_console(n > 1 ? tok[1] : NULL, &out->console);
        if (err) return err;
        const pad_t *pad = &pads[out->console];
        out->report_len = pad->len;
        memcpy(out->report, pad->neutral, sizeof out->report);
        out->ms = COMMAND_DEFAULT_MS;
        int i = 2;
        if (raw) {
            if ((err = parse_raw(pad, n > 2 ? tok[2] : NULL, out))) return err;
            i = 3;
        }
        for (; i < n; i++) {
            if (raw && strncmp(tok[i], "ms=", 3) != 0) return "raw takes only ms=";
            if ((err = press_arg(pad, tok[i], out))) return err;
        }
        return NULL;
    }

    return "unknown command";
}
