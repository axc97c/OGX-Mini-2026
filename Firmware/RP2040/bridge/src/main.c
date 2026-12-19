/* RetroAutomation controller bridge: TCP line commands -> virtual controller presses, opto pulses,
 * console power-sense. See ../README.md for the command set and pinout. */
#include <stdio.h>
#include <string.h>

#include "command.h"
#include "dc_port.h"
#include "lwip/tcp.h"
#include "n64_port.h"
#include "ota.h"
#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"
#include "ps2/ps2_device.h"
#include "switch_usb.h"

#define TCP_PORT 4380
#define OTA_PORT 4242   /* firmware upload, pico-examples ota_update protocol */
#define N64_DATA_PIN 2
#define WIRED_CONSOLES CON_SWITCH   /* N64, PS2, DC: controller-port cables with power-sense */
#define XBOX_SENSE_PIN 13          /* OG Xbox 5 V rail via 10k/20k divider; status only, no controller port */

#ifndef OPTO_ACTIVE_HIGH
#define OPTO_ACTIVE_HIGH 1   /* set to 0 if the opto board's inputs are active low */
#endif

static const uint sense_pins[WIRED_CONSOLES] = { [CON_N64] = 3, [CON_PS2] = 9, [CON_DC] = 12 };
static const uint opto_pins[COMMAND_OPTO_LANES] = {16, 17, 18, 19, 20, 21, 22, 26};

static int s_active = -1;                 /* wired console whose port is answering, -1 = all silent */
static absolute_time_t s_press_end;
static bool s_switch_pressed;             /* Switch pad is on USB, independent of the wired ports */
static absolute_time_t s_switch_end;
static bool s_opto_on[COMMAND_OPTO_LANES];
static absolute_time_t s_opto_end[COMMAND_OPTO_LANES];

/* Up to MAX_CLIENTS connections (launch service, HA polling, a shell), each with its own line buffer.
 * When all are taken, a new connection replaces the one idle longest (e.g. a client that vanished). */
#define MAX_CLIENTS 4
typedef struct {
    struct tcp_pcb *pcb;
    char line[256];
    size_t len;
    bool overflow;
    absolute_time_t last;
} client_t;
static client_t s_clients[MAX_CLIENTS];

static bool powered(console_t c) { return gpio_get(sense_pins[c]); }

static void opto_set(int lane, bool on) {
    gpio_put(opto_pins[lane], on == OPTO_ACTIVE_HIGH);
    s_opto_on[lane] = on;
}

static void set_report(console_t c, const uint8_t *report) {
    if (c == CON_N64) n64_port_set_report(report);
    else if (c == CON_PS2) ps2_port_set_report(report);
    else if (c == CON_DC) dc_port_set_report(report);
}

static void release_active(void) {
    if (s_active == CON_N64) n64_port_stop();
    else if (s_active == CON_PS2) ps2_port_stop();
    else if (s_active == CON_DC) dc_port_stop();
    s_active = -1;
}

static void release_switch(void) {
    static const uint8_t neutral[9] = {0, 0, 0, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80};
    switch_usb_set_report(neutral);
    s_switch_pressed = false;
}

/* Only one wired port answers at a time (one PIO program loaded); a press on another wired console
 * releases the current one. The Switch pad is separate (native USB, no PIO). */
static const char *start_press(const command_t *c) {
    if (c->console == CON_SWITCH) {
        if (strcmp(switch_usb_state(), "off") == 0) return "usb off";
        switch_usb_set_report(c->report);
        s_switch_pressed = true;
        s_switch_end = make_timeout_time_ms(c->ms);
        return NULL;
    }
    if (ota_busy()) return "updating";
    if (!powered(c->console)) return "console off";
    set_report(c->console, c->report);
    if (s_active != (int)c->console) {
        release_active();
        if (c->console == CON_N64) n64_port_start(N64_DATA_PIN);
        else if (c->console == CON_PS2) ps2_port_start();
        else dc_port_start();
        s_active = c->console;
    }
    s_press_end = make_timeout_time_ms(c->ms);
    return NULL;
}

static void format_status(char *out, size_t size) {
    int n = snprintf(out, size, "ok active=%s rumble=n64:%lu,ps2:%lu,dc:%lu power=",
                     s_active < 0 ? "none" : command_console_name((console_t)s_active),
                     (unsigned long)n64_port_rumble_count(), (unsigned long)ps2_port_rumble_count(),
                     (unsigned long)dc_port_rumble_count());
    for (int c = 0; c < WIRED_CONSOLES; c++)
        n += snprintf(out + n, size - n, "%s%s:%s", c ? "," : "", command_console_name((console_t)c),
                      powered((console_t)c) ? "on" : "off");
    n += snprintf(out + n, size - n, ",xbox:%s", gpio_get(XBOX_SENSE_PIN) ? "on" : "off");
    n += snprintf(out + n, size - n, " usb=%s%s opto=", switch_usb_state(), s_switch_pressed ? ",pressing" : "");
    bool any = false;
    for (int i = 0; i < (int)COMMAND_OPTO_LANES; i++)
        if (s_opto_on[i]) { n += snprintf(out + n, size - n, "%s%d", any ? "," : "", i + 1); any = true; }
    if (!any) n += snprintf(out + n, size - n, "none");
    char jb[96];
    n64_port_counters(jb, sizeof(jb));
    n += snprintf(out + n, size - n, " n64io=line:%s,%s", gpio_get(N64_DATA_PIN) ? "hi" : "lo", jb);
    char dcio[128];
    dc_port_counters(dcio, sizeof(dcio));
    n += snprintf(out + n, size - n, " dcio=%s", dcio);
    char ps2io[160];
    ps2_port_counters(ps2io, sizeof(ps2io));
    n += snprintf(out + n, size - n, " ps2io=%s", ps2io);
    snprintf(out + n, size - n, " fw=%d.%d", PICO_CRT0_VERSION_MAJOR, PICO_CRT0_VERSION_MINOR);
}

static void handle_line(const char *line, char *reply, size_t size) {
    command_t c;
    const char *err = command_parse(line, &c);
    if (!err) {
        switch (c.kind) {
        case CMD_PING: snprintf(reply, size, "pong"); return;
        case CMD_STATUS: format_status(reply, size); return;
        case CMD_PRESS:
        case CMD_RAW: err = start_press(&c); break;
        case CMD_RELEASE:
            if (c.console == CON_SWITCH) release_switch();
            else if (s_active == (int)c.console) release_active();
            break;
        case CMD_PULSE:
            opto_set(c.lane - 1, true);
            s_opto_end[c.lane - 1] = make_timeout_time_ms(c.ms);
            break;
        case CMD_USB:
            switch_usb_connect(c.usb_on);
            s_switch_pressed = false;
            break;
        }
    }
    snprintf(reply, size, err ? "err %s" : "ok", err);
}


static void close_client(client_t *c) {
    if (!c->pcb) return;
    tcp_arg(c->pcb, NULL);
    tcp_recv(c->pcb, NULL);
    tcp_err(c->pcb, NULL);
    if (tcp_close(c->pcb) != ERR_OK) tcp_abort(c->pcb);
    c->pcb = NULL;
}

static void send_reply(client_t *c, const char *s) {
    tcp_write(c->pcb, s, strlen(s), TCP_WRITE_FLAG_COPY);
    tcp_write(c->pcb, "\n", 1, TCP_WRITE_FLAG_COPY);
    tcp_output(c->pcb);
}

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    client_t *c = arg;
    (void)err;
    if (!p) { close_client(c); return ERR_OK; }
    c->last = get_absolute_time();
    for (struct pbuf *q = p; q; q = q->next) {
        const char *data = q->payload;
        for (u16_t i = 0; i < q->len; i++) {
            if (data[i] != '\n') {
                if (c->len < sizeof c->line - 1) c->line[c->len++] = data[i];
                else c->overflow = true;
                continue;
            }
            char reply[512];
            c->line[c->len] = '\0';
            if (c->overflow) snprintf(reply, sizeof reply, "err line too long");
            else handle_line(c->line, reply, sizeof reply);
            c->len = 0;
            c->overflow = false;
            send_reply(c, reply);
        }
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static void on_err(void *arg, err_t err) { (void)err; ((client_t *)arg)->pcb = NULL; }

static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err) {
    (void)arg;
    if (err != ERR_OK || !pcb) return ERR_VAL;
    client_t *c = &s_clients[0];
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!s_clients[i].pcb) { c = &s_clients[i]; break; }
        if (absolute_time_diff_us(s_clients[i].last, c->last) > 0) c = &s_clients[i];
    }
    close_client(c);
    c->pcb = pcb;
    c->len = 0;
    c->overflow = false;
    c->last = get_absolute_time();
    tcp_arg(pcb, c);
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    return ERR_OK;
}

static void wifi_connect(void) {
    printf("wifi: connecting to %s\n", WIFI_SSID);
    cyw43_arch_wifi_connect_async(WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK);
}
int main(void) {
    stdio_init_all();

    for (int c = 0; c < WIRED_CONSOLES; c++) {   /* external pull-downs on the board */
        gpio_init(sense_pins[c]);
        gpio_disable_pulls(sense_pins[c]);
    }
    gpio_init(XBOX_SENSE_PIN);
    gpio_disable_pulls(XBOX_SENSE_PIN);
    /* Controller data pins: plain inputs, no pulls, until a press (N64 GP2, PS2 GP4-8, DC GP10-11). */
    static const uint port_pins[] = {N64_DATA_PIN, 4, 5, 6, 7, 8, 10, 11};
    for (unsigned i = 0; i < sizeof port_pins / sizeof port_pins[0]; i++) {
        gpio_init(port_pins[i]);
        gpio_disable_pulls(port_pins[i]);
    }
    for (int i = 0; i < (int)COMMAND_OPTO_LANES; i++) {
        gpio_init(opto_pins[i]);
        gpio_set_dir(opto_pins[i], GPIO_OUT);
        opto_set(i, false);
    }

    /* Wi-Fi first so its PIO program lands in PIO0; the console ports then use what's left. */
    if (cyw43_arch_init()) { printf("wifi: init failed\n"); return 1; }
    cyw43_arch_enable_sta_mode();
    cyw43_wifi_pm(&cyw43_state, CYW43_NO_POWERSAVE_MODE);   /* lower command latency */
    wifi_connect();
    switch_usb_init();

    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    tcp_bind(pcb, IP_ANY_TYPE, TCP_PORT);
    pcb = tcp_listen_with_backlog(pcb, MAX_CLIENTS);
    tcp_accept(pcb, on_accept);
    ota_init(OTA_PORT, release_active);   /* core 1 must be off flash before writes */

    absolute_time_t next_wifi_check = make_timeout_time_ms(10000);
    int last_link = -1;
    for (;;) {
        cyw43_arch_poll();
        switch_usb_task();
        ps2_port_poll();
        if (ota_done()) { cyw43_arch_deinit(); ota_reboot(); }

        if (s_active >= 0 && (time_reached(s_press_end) || !powered((console_t)s_active))) release_active();
        if (s_switch_pressed && time_reached(s_switch_end)) release_switch();

        for (int i = 0; i < (int)COMMAND_OPTO_LANES; i++)
            if (s_opto_on[i] && time_reached(s_opto_end[i])) opto_set(i, false);

        int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
        if (link != last_link) {
            printf("wifi: link %d%s%s\n", link, link == CYW43_LINK_UP ? " ip " : "",
                   link == CYW43_LINK_UP ? ip4addr_ntoa(netif_ip4_addr(netif_list)) : "");
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, link == CYW43_LINK_UP);
            if (link == CYW43_LINK_UP) ota_buy();   /* Wi-Fi works, so keep this image after an update */
            last_link = link;
        }
        if (time_reached(next_wifi_check)) {
            if (link == CYW43_LINK_DOWN || link == CYW43_LINK_FAIL || link == CYW43_LINK_NONET ||
                link == CYW43_LINK_BADAUTH)
                wifi_connect();
            next_wifi_check = make_timeout_time_ms(10000);
        }
    }
}
