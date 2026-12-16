#include "switch_usb.h"

#include <string.h>

#include "tusb.h"

/* Descriptors from OGX-Mini-2026 Descriptors/SwitchProDevice.h (VID 057E, PID 2009). The configuration
 * advertises remote wakeup (0xA0), which is how a press wakes a sleeping host. */
static const uint8_t DEVICE_DESCRIPTOR[] = {
    0x12, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x7E, 0x05, 0x09, 0x20, 0x10, 0x02, 0x01, 0x02, 0x03, 0x01,
};
static const uint8_t CONFIGURATION_DESCRIPTOR[] = {
    0x09, 0x02, 0x29, 0x00, 0x01, 0x01, 0x00, 0xA0, 0xFA,
    0x09, 0x04, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0xCB, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x40, 0x00, 0x08,
    0x07, 0x05, 0x01, 0x03, 0x40, 0x00, 0x08,
};
static const uint8_t REPORT_DESCRIPTOR[] = {
    0x05, 0x01, 0x15, 0x00, 0x09, 0x04, 0xA1, 0x01,
    0x85, 0x30, 0x05, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x0A, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0A, 0x55, 0x00, 0x65, 0x00, 0x81, 0x02,
    0x05, 0x09, 0x19, 0x0B, 0x29, 0x0E, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x04, 0x81, 0x02,
    0x75, 0x01, 0x95, 0x02, 0x81, 0x03,
    0x0B, 0x01, 0x00, 0x01, 0x00, 0xA1, 0x00,
    0x0B, 0x30, 0x00, 0x01, 0x00, 0x0B, 0x31, 0x00, 0x01, 0x00, 0x0B, 0x32, 0x00, 0x01, 0x00, 0x0B, 0x35, 0x00, 0x01, 0x00,
    0x15, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00, 0x75, 0x10, 0x95, 0x04, 0x81, 0x02,
    0xC0,
    0x0B, 0x39, 0x00, 0x01, 0x00, 0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3B, 0x01, 0x65, 0x14, 0x75, 0x04, 0x95, 0x01, 0x81, 0x02,
    0x05, 0x09, 0x19, 0x0F, 0x29, 0x12, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x04, 0x81, 0x02,
    0x75, 0x08, 0x95, 0x34, 0x81, 0x03,
    0x06, 0x00, 0xFF, 0x85, 0x21, 0x09, 0x01, 0x75, 0x08, 0x95, 0x3F, 0x81, 0x03,
    0x85, 0x81, 0x09, 0x02, 0x75, 0x08, 0x95, 0x3F, 0x81, 0x03,
    0x85, 0x01, 0x09, 0x03, 0x75, 0x08, 0x95, 0x3F, 0x91, 0x83,
    0x85, 0x10, 0x09, 0x04, 0x75, 0x08, 0x95, 0x3F, 0x91, 0x83,
    0x85, 0x80, 0x09, 0x05, 0x75, 0x08, 0x95, 0x3F, 0x91, 0x83,
    0x85, 0x82, 0x09, 0x06, 0x75, 0x08, 0x95, 0x3F, 0x91, 0x83,
    0xC0,
};
static const char *const STRINGS[] = {NULL, "Nintendo Co., Ltd.", "Pro Controller", "000000000001"};
static const uint8_t MAC[6] = {0x7C, 0xBB, 0x8A, 0x12, 0x34, 0x56};

enum {
    REPORT_ID_STANDARD = 0x30, REPORT_ID_SUBCMD = 0x21, REPORT_ID_USB_INIT = 0x81,
    SUBCMD_BT_PAIR = 0x01, SUBCMD_DEVICE_INFO = 0x02, SUBCMD_SET_MODE = 0x03, SUBCMD_TRIGGER = 0x04,
    SUBCMD_SHIPMENT = 0x08, SUBCMD_SPI_READ = 0x10, SUBCMD_NFC_IR_CFG = 0x21, SUBCMD_NFC_IR_STATE = 0x22,
    SUBCMD_SET_PLAYER = 0x30, SUBCMD_IMU = 0x40, SUBCMD_IMU_SENS = 0x41, SUBCMD_VIBRATION = 0x48,
};

static bool s_connected;
static uint8_t s_pad[9] = {0, 0, 0, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80};
static uint8_t s_report[63];          /* timer, battery, pad[9], vibration, 51 bytes data/reply */
static uint8_t s_pending[64];         /* last output report from the host (byte 0 = report ID) */
static bool s_has_pending_subcmd;
static uint8_t s_usb_init[64];
static bool s_has_pending_usb_init;
static uint8_t s_timer;
static uint8_t s_vibration = 0x0A;

void switch_usb_init(void) {
    tusb_init();
    tud_disconnect();
}

void switch_usb_connect(bool on) {
    static const uint8_t neutral[9] = {0, 0, 0, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80};
    memcpy(s_pad, neutral, sizeof s_pad);
    s_has_pending_subcmd = s_has_pending_usb_init = false;
    if (on) tud_connect();
    else tud_disconnect();
    s_connected = on;
}

void switch_usb_set_report(const uint8_t report[9]) {
    memcpy(s_pad, report, sizeof s_pad);
    if (tud_suspended()) tud_remote_wakeup();
}

const char *switch_usb_state(void) {
    if (!s_connected) return "off";
    if (tud_suspended()) return "suspended";
    return tud_mounted() ? "mounted" : "on";
}

static void build_header(void) {
    memset(s_report, 0, sizeof s_report);
    s_report[0] = s_timer++;
    s_report[1] = 0x81;                     /* battery full, USB powered */
    memcpy(&s_report[2], s_pad, sizeof s_pad);
    s_report[11] = s_vibration;
}

/* Subcommand replies, as OGX's SwitchDevice::build_subcommand_reply (calibration data included). */
static void build_subcommand_reply(void) {
    build_header();
    uint8_t *r = &s_report[12];
    uint8_t sub = s_pending[10];
    switch (sub) {
    case SUBCMD_BT_PAIR: r[0] = 0x81; r[1] = 0x01; r[2] = 0x03; break;
    case SUBCMD_DEVICE_INFO:
        r[0] = 0x82; r[1] = 0x02; r[2] = 0x03; r[3] = 0x48; r[4] = 0x03; r[5] = 0x02;
        memcpy(r + 6, MAC, 6);
        r[12] = 0x01; r[13] = 0x01;
        break;
    case SUBCMD_SHIPMENT: r[0] = 0x80; r[1] = 0x08; break;
    case SUBCMD_SET_MODE: r[0] = 0x80; r[1] = 0x03; break;
    case SUBCMD_TRIGGER: r[0] = 0x83; r[1] = 0x04; break;
    case SUBCMD_IMU: r[0] = 0x80; r[1] = 0x40; break;
    case SUBCMD_IMU_SENS: r[0] = 0x80; r[1] = 0x41; break;
    case SUBCMD_VIBRATION: r[0] = 0x80; r[1] = 0x48; break;
    case SUBCMD_SET_PLAYER: r[0] = 0x80; r[1] = 0x30; break;
    case SUBCMD_NFC_IR_STATE: r[0] = 0x80; r[1] = 0x22; break;
    case SUBCMD_NFC_IR_CFG:
        r[0] = 0xA0; r[1] = 0x21;
        r[2] = 0x01; r[3] = 0x00; r[4] = 0xFF; r[5] = 0x00; r[6] = 0x08; r[7] = 0x00; r[8] = 0x1B; r[9] = 0x01;
        r[37] = 0xC8;
        break;
    case SUBCMD_SPI_READ: {
        static const uint8_t stick_params[18] = {0x0F, 0x30, 0x61, 0x96, 0x30, 0xF3, 0xD4, 0x14, 0x54,
                                                 0x41, 0x15, 0x54, 0xC7, 0x79, 0x9C, 0x33, 0x36, 0x63};
        static const uint8_t l_cal[9] = {0xD4, 0x75, 0x61, 0xE5, 0x87, 0x7C, 0xEC, 0x55, 0x61};
        static const uint8_t r_cal[9] = {0x5D, 0xD8, 0x7F, 0x18, 0xE6, 0x61, 0x86, 0x65, 0x5D};
        uint8_t lo = s_pending[11], hi = s_pending[12], len = s_pending[15];
        r[0] = 0x90; r[1] = 0x10; r[2] = lo; r[3] = hi; r[6] = len;
        if (len > 51 - 7) len = 51 - 7;
        if (hi == 0x60 && lo == 0x00) memset(r + 7, 0xFF, 16);
        else if (hi == 0x60 && lo == 0x50) { memset(r + 7, 0x32, 3); memset(r + 10, 0xFF, 10); }
        else if (hi == 0x60 && lo == 0x80) {
            r[7] = 0x50; r[8] = 0xFD; r[9] = 0x00; r[10] = 0x00; r[11] = 0xC6; r[12] = 0x0F;
            memcpy(r + 13, stick_params, 18);
        }
        else if (hi == 0x60 && lo == 0x98) memcpy(r + 7, stick_params, 18);
        else if (hi == 0x80 && lo == 0x10) memset(r + 7, 0xFF, 3);
        else if (hi == 0x60 && lo == 0x3D) {
            memcpy(r + 7, l_cal, 9); memcpy(r + 16, r_cal, 9);
            r[25] = 0xFF; memset(r + 26, 0x32, 3); memset(r + 29, 0xFF, 3);
        }
        else memset(r + 7, 0xFF, len);   /* includes 0x6020 IMU calibration: IMU isn't emulated */
        break;
    }
    default: r[0] = 0x80; r[1] = sub; break;
    }
}

void switch_usb_task(void) {
    tud_task();
    if (!s_connected || !tud_mounted() || !tud_hid_ready()) return;

    /* USB init handshake (0x80 xx) is answered on report 0x81 before anything else. */
    if (s_has_pending_usb_init) {
        tud_hid_report(REPORT_ID_USB_INIT, s_usb_init + 1, 63);
        s_has_pending_usb_init = false;
        return;
    }
    if (s_has_pending_subcmd) {
        build_subcommand_reply();
        tud_hid_report(REPORT_ID_SUBCMD, s_report, sizeof s_report);
        s_has_pending_subcmd = false;
        return;
    }
    build_header();
    tud_hid_report(REPORT_ID_STANDARD, s_report, sizeof s_report);
}

/* ---- TinyUSB callbacks ---- */

uint8_t const *tud_descriptor_device_cb(void) { return DEVICE_DESCRIPTOR; }

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) { (void)index; return CONFIGURATION_DESCRIPTOR; }

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) { (void)instance; return REPORT_DESCRIPTOR; }

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static uint16_t desc[32];
    unsigned n;
    if (index == 0) { desc[1] = 0x0409; n = 1; }
    else {
        if (index >= sizeof STRINGS / sizeof STRINGS[0]) return NULL;
        const char *s = STRINGS[index];
        for (n = 0; s[n] && n < 31; n++) desc[1 + n] = (uint8_t)s[n];
    }
    desc[0] = (uint16_t)(TUSB_DESC_STRING << 8 | (2 * n + 2));
    return desc;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t *buffer,
                               uint16_t reqlen) {
    (void)instance;
    if (report_type != HID_REPORT_TYPE_INPUT || reqlen < 64) return 0;
    if (report_id == REPORT_ID_USB_INIT) {
        if (!s_has_pending_usb_init) return 0;
        memcpy(buffer, s_usb_init, 64);
        s_has_pending_usb_init = false;
        return 64;
    }
    if (report_id != REPORT_ID_STANDARD && report_id != REPORT_ID_SUBCMD) return 0;
    buffer[0] = report_id;
    memcpy(buffer + 1, s_report, 63);
    return 64;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t const *buffer,
                           uint16_t bufsize) {
    (void)instance; (void)report_type;
    if (bufsize > sizeof s_pending) bufsize = sizeof s_pending;
    memset(s_pending, 0, sizeof s_pending);
    memcpy(s_pending, buffer, bufsize);

    if (bufsize >= 2 && buffer[0] == 0x80) {           /* USB init: MAC, handshake, baud, no-timeout */
        memset(s_usb_init, 0, sizeof s_usb_init);
        s_usb_init[0] = REPORT_ID_USB_INIT;
        s_usb_init[1] = buffer[1];
        if (buffer[1] == 0x01) { s_usb_init[3] = 0x03; memcpy(s_usb_init + 4, MAC, 6); }   /* 0x03 = Pro */
        s_has_pending_usb_init = true;
    } else if (bufsize >= 11) {                        /* rumble + subcommand (not rumble-only 0x10) */
        uint8_t cmd = buffer[0] ? buffer[0] : report_id;
        if (cmd == 0x01 || cmd == 0x11 || cmd == 0x12) s_has_pending_subcmd = true;
    }
}
