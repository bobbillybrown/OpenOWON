/* The Link's own updater (mupd.c, as upstream has it) installs an image into a small model of the bootloader's receiving
 * end. The model is mine, from what #25 describes, no OWON code in it:
 *
 *   - every pack but the last announced one is written at 10,240 bytes
 *   - the last one ends when its length is not 0 and equals r6. Otherwise r6 takes the length, and the bootloader looks
 *     again 200 ms later. Nothing sets r6 before that
 *
 *   cc -I MUPD_DIR -o link_install link_install.c MUPD_DIR/mupd.c MUPD_DIR/sha256.c
 *   ./link_install IMAGE.bin R6 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mupd.h"

#define BYTE_US 87u                             /* 115200 baud */
static uint8_t image[300000], flash[300000], wire[400000], pack[MUPD_PACK], reply[64];
static size_t queued, taken, replies;
static uint32_t now_us, r6, length, look_at;
static int state, count, packs;                 /* state: 0 start, 1 area, 2 count, 3 packs, 4 exit */

static void send(void *c, const uint8_t *b, size_t n) { (void)c; memcpy(wire + queued, b, n); queued += n; }
static uint32_t ms(void *c) { (void)c; return now_us / 1000; }
static const mupd_io_t io = { NULL, send, ms, NULL, NULL };
static void ack(void) { reply[replies++] = '7'; }

static void write_pack(void)                    /* halfwords: one odd byte takes a stale one along */
{
    memcpy(flash + (size_t)packs++ * MUPD_PACK, pack, (length + 1) / 2 * 2);
    length = 0;
    ack();
}

static void receive(uint8_t b)
{
    static char last[5];
    if (state == 0 || (state == 1 && b != MUPD_AREA_APP)) {
        memmove(last, last + 1, 4);
        last[4] = (char)b;
        if (!memcmp(last, "start", 5)) { state = 1; ack(); }
    } else if (state == 1) { memset(flash, 0xFF, sizeof flash); state = 2; ack(); }
    else if (state == 2) { count = b; state = 3; ack(); }
    else if (state == 3 && packs < count) {
        if (length < MUPD_PACK) pack[length++] = b;
        if (packs < count - 1 && length == MUPD_PACK) write_pack();
    }
}

static void look(void)                          /* the bootloader's look at the last pack */
{
    if (state != 3 || packs != count - 1 || !length || now_us < look_at) return;
    if (length == r6) write_pack();
    else { r6 = length; look_at = now_us + 200000; }
}

int main(int argc, char **argv)
{
    static mupd_t u;
    FILE *f = argc == 3 ? fopen(argv[1], "rb") : NULL;
    if (!f) { fprintf(stderr, "usage: link_install IMAGE.bin R6\n"); return 2; }
    size_t len = fread(image, 1, sizeof image, f), wrong = 0;
    fclose(f);
    r6 = (uint32_t)strtoul(argv[2], NULL, 0);
    if (mupd_start(&u, &io, image, len, false, MUPD_ENTRY_WAIT)) { printf("refused: %s\n", mupd_error(&u)); return 1; }
    while (mupd_state(&u) != MUPD_DONE && mupd_state(&u) != MUPD_FAILED) {
        now_us += BYTE_US;
        if (taken < queued) receive(wire[taken++]);
        look();
        if (replies) { mupd_rx(&u, reply, replies); replies = 0; }
        mupd_tick(&u);
        if (taken == queued) taken = queued = 0;
    }
    for (size_t i = 0; i < len; i++) wrong += flash[i] != image[i];
    printf("r6 = %s: the Link says %s, %zu of %zu bytes wrong\n", argv[2],
           mupd_state(&u) == MUPD_DONE ? "Done" : mupd_error(&u), wrong, len);
    return wrong != 0;
}
