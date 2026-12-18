/* Firmware update over Wi-Fi, adapted from pico-examples pico_w/wifi/ota_update (BSD-3-Clause,
 * Copyright (c) 2022 Raspberry Pi (Trading) Ltd.). Same wire protocol, so the example's
 * python_ota_update.py (copied to tools/ota_update.py) is the sender:
 *   the host sends the UF2 (minus its first, absolute block) in 2048-byte chunks of 4 UF2 blocks;
 *   after each chunk but the last the Pico replies with the chunk's SHA-256.
 * The UF2 goes into whichever A/B partition isn't running (the bootrom picks it); ota_done() then
 * tells main to reboot into it. The new image is TBYB: it must call ota_buy() in time or the bootrom
 * goes back to the old one.
 * Changes from the example: lwIP poll mode, flash errors end the upload, refuses to write if there is
 * no target partition or the image doesn't fit. */
#include "ota.h"

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"   /* first: the boot/ headers need pico.h */
#include "pico/bootrom.h"
#include "pico/sha256.h"
#include "boot/picobin.h"
#include "boot/picoboot.h"
#include "boot/uf2.h"
#include "lwip/tcp.h"

#define BUF_SIZE 2048
#define SECTOR 4096u

static struct {
    struct tcp_pcb *client;
    uint8_t buf[BUF_SIZE] __attribute__((aligned(4)));
    uint8_t hash[SHA256_RESULT_BYTES] __attribute__((aligned(4)));
    int recv_len;
    uint32_t num_blocks, blocks_done, family_id;
    uint32_t flash_update;       /* XIP address of the target partition, passed to the reboot */
    int32_t write_offset;        /* UF2 target address -> flash storage offset */
    uint32_t write_size;
    uint32_t highest_erased_sector;
    bool done;
} s;

static uint8_t workarea[4 * 1024] __attribute__((aligned(4)));
static void (*s_on_start)(void);

static void reset(void) {
    s.recv_len = 0;
    s.num_blocks = s.blocks_done = 0;
    s.highest_erased_sector = 0;
}

static void abort_client(void) {   /* from inside a callback: caller returns ERR_ABRT */
    tcp_arg(s.client, NULL);
    tcp_recv(s.client, NULL);
    tcp_err(s.client, NULL);
    tcp_abort(s.client);
    s.client = NULL;
}

static err_t fail(const char *why) {
    printf("ota: failed: %s\n", why);
    abort_client();
    reset();
    return ERR_ABRT;
}

static int flash_op(uint32_t op, uint32_t addr, uint32_t len, void *data) {
    struct cflash_flags f = {.flags = (op << CFLASH_OP_LSB) | (CFLASH_SECLEVEL_VALUE_SECURE << CFLASH_SECLEVEL_LSB) |
                                 (CFLASH_ASPACE_VALUE_STORAGE << CFLASH_ASPACE_LSB)};
    /* Storage addresses are flash offsets based at XIP_BASE (as in the example); a bare offset is out of
     * bounds and gets -4. */
    return rom_flash_op(f, XIP_BASE + addr, len, data);   /* SDK wrapper: IRQs off on this core while it runs */
}

/* First block: find the partition the bootrom would put this family's UF2 in (the one not running). */
static bool start(const struct uf2_block *b) {
    resident_partition_t p;
    rom_flash_flush_cache();
    int rc = rom_get_uf2_target_partition(workarea, sizeof workarea, b->file_size, &p);
    if (rc < 0) { printf("ota: no target partition (%d)\n", rc); return false; }
    uint32_t first = (p.permissions_and_location & PICOBIN_PARTITION_LOCATION_FIRST_SECTOR_BITS) >>
                     PICOBIN_PARTITION_LOCATION_FIRST_SECTOR_LSB;
    uint32_t last = (p.permissions_and_location & PICOBIN_PARTITION_LOCATION_LAST_SECTOR_BITS) >>
                    PICOBIN_PARTITION_LOCATION_LAST_SECTOR_LSB;
    s.num_blocks = b->num_blocks;
    s.family_id = b->file_size;
    s.flash_update = first * SECTOR + XIP_BASE;
    s.write_offset = (int32_t)(first * SECTOR) - (int32_t)(b->target_addr - XIP_BASE);
    s.write_size = (last + 1 - first) * SECTOR;
    if (s.num_blocks * 256 > s.write_size) { printf("ota: image too big\n"); return false; }
    printf("ota: writing %lu blocks to partition at %lx\n", (unsigned long)s.num_blocks,
           (unsigned long)(first * SECTOR));
    if (s_on_start) s_on_start();
    return true;
}

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    (void)arg; (void)err;
    if (!p) { abort_client(); reset(); return ERR_ABRT; }   /* sender gave up mid-way */
    int left = BUF_SIZE - s.recv_len;
    s.recv_len += pbuf_copy_partial(p, s.buf + s.recv_len, p->tot_len > left ? left : p->tot_len, 0);
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    if (s.recv_len < BUF_SIZE) return ERR_OK;

    for (int i = 0; i < BUF_SIZE / (int)sizeof(struct uf2_block); i++) {
        const struct uf2_block *b = (const struct uf2_block *)(s.buf + i * sizeof(struct uf2_block));
        if (s.num_blocks == 0 && !start(b)) return fail("bad first block");
        if (b->block_no != s.blocks_done) return fail("block number");
        if (b->file_size != s.family_id) return fail("family id");
        uint32_t off = b->target_addr - XIP_BASE + s.write_offset;
        uint32_t sector = off / SECTOR;
        if (sector + 1 > s.highest_erased_sector) {   /* erase each sector once, before its first write */
            if (flash_op(CFLASH_OP_VALUE_ERASE, sector * SECTOR, SECTOR, NULL)) return fail("flash erase");
            s.highest_erased_sector = sector + 1;
        }
        if (flash_op(CFLASH_OP_VALUE_PROGRAM, off, 256, (void *)b->data)) return fail("flash write");
        if (++s.blocks_done == s.num_blocks) {
            printf("ota: complete\n");
            abort_client();
            s.done = true;
            return ERR_ABRT;
        }
    }
    pico_sha256_state_t sha;
    if (pico_sha256_start_blocking(&sha, SHA256_BIG_ENDIAN, true) != PICO_OK) return fail("sha256");
    pico_sha256_update_blocking(&sha, s.buf, BUF_SIZE);
    pico_sha256_finish(&sha, (sha256_result_t *)s.hash);
    s.recv_len = 0;
    tcp_write(pcb, s.hash, sizeof s.hash, TCP_WRITE_FLAG_COPY);
    tcp_output(pcb);
    return ERR_OK;
}

static void on_err(void *arg, err_t err) { (void)arg; (void)err; s.client = NULL; reset(); }

static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err) {
    (void)arg;
    if (err != ERR_OK || !pcb) return ERR_VAL;
    if (s.client) { tcp_abort(pcb); return ERR_ABRT; }   /* one upload at a time */
    s.client = pcb;
    reset();
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    return ERR_OK;
}

void ota_init(uint16_t port, void (*on_start)(void)) {
    s_on_start = on_start;
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    tcp_bind(pcb, IP_ANY_TYPE, port);
    pcb = tcp_listen_with_backlog(pcb, 1);
    tcp_accept(pcb, on_accept);
}

bool ota_done(void) { return s.done; }

bool ota_busy(void) { return s.client && s.num_blocks; }

void ota_reboot(void) {
    rom_reboot(REBOOT2_FLAG_REBOOT_TYPE_FLASH_UPDATE, 1000, s.flash_update, 0);
    for (;;) tight_loop_contents();
}

void ota_buy(void) {
    static bool bought;
    if (bought) return;
    bought = true;
    /* Not gated on the boot type: a UF2 copied in BOOTSEL also boots as a TBYB trial and must buy too. */
    int rc = rom_explicit_buy(workarea, sizeof workarea);
    printf("ota: bought this image (%d)\n", rc);
}
