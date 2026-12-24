/* Small things the Link firmware needs that are worth testing on the host:
 * the page's command allowlist, just-enough JSON, the meter's state line.
 */
#ifndef LINKUTIL_H
#define LINKUTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A SCPI line from the page: every ';'-separated part must start with an
 * allowed header. Nothing that can write the factory page, enter the
 * bootloader or change the link itself is on the list. */
bool   lu_allowed(const char *scpi);

size_t lu_json_esc(char *out, size_t cap, const char *s);
/* As much of *s as fits, whole escapes only; *s moves past it (issue #55:
 * a long text sent in pieces). The length written, 0 at the end. */
size_t lu_json_esc_part(char *out, size_t cap, const char **s);
/* "key": "value" (unescaped into out) / "key": number, anywhere in a flat object. */
bool   lu_json_str(const char *json, const char *key, char *out, size_t cap);
bool   lu_json_int(const char *json, const char *key, long *v);

/* The SCPI port's line splitter (TCP 5025): CR, LF or CRLF ends a line;
 * empty lines vanish; a line longer than LU_LINE_MAX is dropped whole. */
#define LU_LINE_MAX 383          /* the mux's command limit, less the newline */
typedef struct { char b[LU_LINE_MAX + 1]; size_t n; bool over; } lu_lines_t;
void   lu_lines_init(lu_lines_t *l);
void   lu_lines_feed(lu_lines_t *l, const uint8_t *b, size_t n,
                     void (*line)(void *ctx, const char *s), void *ctx);

/* An ESP32 app image (the Link's update): the image magic 0xE9 and the app
 * description's magic 0xABCD5432 at offset 32. The full image starts with
 * the bootloader's header instead, and must never go into an OTA slot. */
bool   lu_esp_app_image(const uint8_t *b, size_t n);

/* "k=v;k=v" (SYST:STAT? / S records) */
bool   lu_state_get(const char *st, const char *key, char *out, size_t cap);
long   lu_state_int(const char *st, const char *key, long dflt);

/* Claim the link again? OpenOWON was claimed (it may print nothing by itself),
 * but no link record has come for LU_RECLAIM_MS: something turned link mode
 * off (a USB program's SYST:LINK OFF through the mux). At most once per
 * LU_RECLAIM_MS. Times in ms, wrap-safe. */
#define LU_RECLAIM_MS 3000u
bool   lu_reclaim_due(uint32_t now, uint32_t last_record, uint32_t last_claim);

/* Wi-Fi transmit power, in 0.25 dBm (esp_wifi_set_max_tx_power): kept to
 * LU_TXQ_MIN..LU_TXQ_MAX. A trial joins the saved network n times at one
 * level (1..LU_TRIAL_MAX), then hands back -1: the glue restores the saved
 * level and rejoins, so a level where nothing joins can't strand the Link. */
#define LU_TXQ_MIN     8         /* 2 dBm */
#define LU_TXQ_MAX    80         /* 20 dBm */
#define LU_TRIAL_MAX  20
typedef struct { int qdbm, n, i; bool active; } lu_trial_t;
int    lu_txq_clamp(int qdbm);
void   lu_trial_start(lu_trial_t *t, int qdbm, int n);
int    lu_trial_next(lu_trial_t *t);

#endif
