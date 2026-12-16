/* Host unit tests for the bridge's pure logic (command parser, pad bytes, N64 pak). Run with test/run.sh. */
#include <stdio.h>
#include <string.h>
#include "command.h"
#include "n64_pak.h"
#include "ps2_rumble.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_BYTES(got, ...) do { const uint8_t exp_[] = { __VA_ARGS__ }; CHECK(memcmp((got), exp_, sizeof exp_) == 0); } while (0)

static command_t parse_ok(const char *line) {
    command_t c;
    const char *err = command_parse(line, &c);
    if (err) printf("  unexpected error for \"%s\": %s\n", line, err);
    CHECK(err == NULL);
    return c;
}

static void expect_err(const char *line) {
    command_t c;
    const char *err = command_parse(line, &c);
    if (!err) printf("  expected error for \"%s\"\n", line);
    CHECK(err != NULL);
}

static void test_simple_commands(void) {
    CHECK(parse_ok("ping").kind == CMD_PING);
    CHECK(parse_ok("ping\r").kind == CMD_PING);
    CHECK(parse_ok("STATUS").kind == CMD_STATUS);
    command_t c = parse_ok("release n64");
    CHECK(c.kind == CMD_RELEASE && c.console == CON_N64);
    expect_err("release");
    expect_err("release snes");
    expect_err("");
    expect_err("launch 5");
}

static void test_pulse(void) {
    command_t c = parse_ok("pulse 1 200");
    CHECK(c.kind == CMD_PULSE && c.lane == 1 && c.ms == 200);
    CHECK(parse_ok("pulse 8 2000").lane == 8);
    expect_err("pulse 0 200");
    expect_err("pulse 9 200");
    expect_err("pulse 1 2001");
    expect_err("pulse 1 0");
    expect_err("pulse 1");
    expect_err("pulse 1 20x");
}

static void test_press_n64(void) {
    command_t c = parse_ok("press n64 A START DU x=12 y=-40 ms=500");
    CHECK(c.kind == CMD_PRESS && c.console == CON_N64 && c.ms == 500);
    CHECK(c.report_len == 4);
    CHECK_BYTES(c.report, 0x80 | 0x10 | 0x08, 0x00, 12, (uint8_t)-40);

    c = parse_ok("press n64 l cr b z dd dl dr cu cd cl r");
    CHECK(c.ms == COMMAND_DEFAULT_MS);
    CHECK_BYTES(c.report, 0x40 | 0x20 | 0x04 | 0x02 | 0x01, 0x20 | 0x10 | 0x08 | 0x04 | 0x02 | 0x01, 0, 0);

    c = parse_ok("press n64 ms=60000");                      /* neutral pad, plugged in */
    CHECK(c.ms == 60000);
    CHECK_BYTES(c.report, 0, 0, 0, 0);

    CHECK_BYTES(parse_ok("press n64 x=-128 y=127").report, 0, 0, 0x80, 0x7F);
    expect_err("press n64 Q");
    expect_err("press n64 CROSS");                            /* PS2 name on N64 */
    expect_err("press n64 x=128");
    expect_err("press n64 lx=1");
    expect_err("press n64 ms=60001");
    expect_err("press n64 ms=0");
    expect_err("press");
}

static void test_press_ps2(void) {
    /* Wire order of the 0x42 poll reply after the header: buttons (active low) x2, RX, RY, LX, LY. */
    command_t c = parse_ok("press ps2 CROSS UP lx=-128 ry=127");
    CHECK(c.console == CON_PS2 && c.report_len == 6);
    CHECK_BYTES(c.report, (uint8_t)~0x10, (uint8_t)~0x40, 0x80, 0xFF, 0x00, 0x80);
    c = parse_ok("press ps2 select l3 r3 start right down left l2 r2 l1 r1 triangle circle square");
    CHECK_BYTES(c.report, (uint8_t)~0xEF, (uint8_t)~0xBF, 0x80, 0x80, 0x80, 0x80);
    expect_err("press ps2 A");
}

static void test_press_dc(void) {
    /* Maple controller condition: buttons (16-bit LE, active low), RT, LT, X, Y, X2, Y2. */
    command_t c = parse_ok("press dc A START lt=255 x=-1");
    CHECK(c.console == CON_DC && c.report_len == 8);
    CHECK_BYTES(c.report, 0xF3, 0xFF, 0x00, 0xFF, 0x7F, 0x80, 0x80, 0x80);
    c = parse_ok("press dc c b up down left right z y x d rt=1");
    CHECK_BYTES(c.report, (uint8_t)~0xF3, (uint8_t)~0x0F, 0x01, 0x00, 0x80, 0x80, 0x80, 0x80);
    expect_err("press dc lt=-1");
    expect_err("press dc rt=256");
}

static void test_raw(void) {
    command_t c = parse_ok("raw n64 0F00a020 ms=250");
    CHECK(c.kind == CMD_RAW && c.console == CON_N64 && c.ms == 250 && c.report_len == 4);
    CHECK_BYTES(c.report, 0x0F, 0x00, 0xA0, 0x20);
    CHECK(parse_ok("raw ps2 FFFF80808080").report_len == 6);
    CHECK(parse_ok("raw dc FFFF000080808080").ms == COMMAND_DEFAULT_MS);
    expect_err("raw n64 0F00");
    expect_err("raw n64 0F00A0200");
    expect_err("raw n64 0F00A0ZZ");
    expect_err("raw n64");
    CHECK(parse_ok("raw switch 000000000880000880").report_len == 9);
}

static void test_switch(void) {
    /* Pro Controller input: buttons x3 (right, shared, left incl. d-pad), left stick, right stick, each stick
     * two 12-bit values packed little endian (0x800 = centre). */
    command_t c = parse_ok("press switch a home up lx=127 ry=-128");
    CHECK(c.console == CON_SWITCH && c.report_len == 9);
    CHECK_BYTES(c.report, 0x08, 0x10, 0x02, 0xF0, 0x0F, 0x80, 0x00, 0x08, 0x00);
    c = parse_ok("press switch y x b r zr minus plus r3 l3 capture down right left l zl");
    CHECK_BYTES(c.report, 0xC7, 0x2F, 0xCD, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80);
    CHECK_BYTES(parse_ok("press switch ly=127 rx=-1").report + 3, 0x00, 0x08, 0xFF, 0xF0, 0x07, 0x80);
    expect_err("press switch cross");
    expect_err("press switch lx=128");

    c = parse_ok("usb on");
    CHECK(c.kind == CMD_USB && c.usb_on);
    c = parse_ok("usb off");
    CHECK(c.kind == CMD_USB && !c.usb_on);
    expect_err("usb");
    expect_err("usb maybe");
    CHECK(parse_ok("release switch").console == CON_SWITCH);
}

static void test_ps2_rumble(void) {
    /* 0x4D maps poll command bytes to motors: 0x00 = small motor (on when bit 0 set), 0x01 = large (PWM). */
    const uint8_t map[6] = {0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(ps2_motor_on(map, 0, 0x01));
    CHECK(!ps2_motor_on(map, 0, 0x00));
    CHECK(!ps2_motor_on(map, 0, 0xFE));
    CHECK(ps2_motor_on(map, 1, 0x40));
    CHECK(!ps2_motor_on(map, 1, 0x00));
    CHECK(!ps2_motor_on(map, 2, 0xFF));
    CHECK(!ps2_motor_on(map, 6, 0xFF));
}

/* Reference CRC: polynomial 0x85 by long division of the message with 8 zero bits appended. */
static uint8_t ref_crc(const uint8_t *d, int n) {
    unsigned reg = 0;
    for (int i = 0; i < n + 1; i++)
        for (int b = 7; b >= 0; b--) {
            unsigned bit = i < n ? (d[i] >> b) & 1 : 0;
            reg = (reg << 1) | bit;
            if (reg & 0x100) reg ^= 0x185;
        }
    return (uint8_t)reg;
}

static void test_n64_pak(void) {
    uint8_t d[32] = {0};
    CHECK(n64_pak_crc(d) == 0x00);
    memset(d, 0x80, sizeof d);
    CHECK(n64_pak_crc(d) == ref_crc(d, 32));
    for (int i = 0; i < 32; i++) d[i] = (uint8_t)(i * 37 + 5);
    CHECK(n64_pak_crc(d) == ref_crc(d, 32));
    memset(d, 0xFF, sizeof d);
    CHECK(n64_pak_crc(d) == ref_crc(d, 32));

    /* Address field: top 11 bits are the address, low 5 bits its CRC. */
    CHECK(n64_pak_address(0xC01B) == 0xC000);
    CHECK(n64_pak_address(0x8001) == 0x8000);

    /* Reads: rumble pak identifies itself with 0x80 at 0x8000. */
    uint8_t buf[32];
    n64_pak_read(0x8000, buf);
    CHECK(buf[0] == 0x80 && buf[31] == 0x80);
    n64_pak_read(0x0000, buf);
    CHECK(buf[0] == 0x00 && buf[31] == 0x00);

    /* Writes: motor on = nonzero data to 0xC000. */
    memset(d, 0x01, sizeof d);
    CHECK(n64_pak_is_rumble_on(0xC000, d));
    memset(d, 0x00, sizeof d);
    CHECK(!n64_pak_is_rumble_on(0xC000, d));
    memset(d, 0x80, sizeof d);
    CHECK(!n64_pak_is_rumble_on(0x8000, d));
}

int main(void) {
    test_simple_commands();
    test_pulse();
    test_press_n64();
    test_press_ps2();
    test_press_dc();
    test_raw();
    test_switch();
    test_ps2_rumble();
    test_n64_pak();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
