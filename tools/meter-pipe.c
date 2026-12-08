/* HOST ONLY. The whole meter (the real lib/app on the simulated board) with
 * its serial port on stdin/stdout, in real time: what an ESP32 or the Link
 * bridge would talk to. scripts/link-bridge.py --pipe build/meter-pipe.
 *
 * The simulated input wanders slowly (a light-dependent resistor on ohms,
 * a drifting voltage on DC V) so plots have something to show.
 */
#define _POSIX_C_SOURCE 200809L   /* nanosleep under -std=c11 on glibc */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "sim_board.h"

int main(void)
{
    static app_t app;
    sim_board_init(NULL);
    sim_world_t *w = sim_hy3131_world();
    app_init(&app, sim_board_platform());
    setvbuf(stdout, NULL, _IONBF, 0);
    char in[512];
    size_t inn = 0;
    double lv = 4.4, tgt = 4.4;
    srand(1);
    for (uint32_t t = 0;; t += 10) {
        fd_set fs;
        FD_ZERO(&fs);
        FD_SET(0, &fs);
        struct timeval tv = { 0, 0 };
        if (select(1, &fs, NULL, NULL, &tv) > 0) {
            char b[256];
            ssize_t n = read(0, b, sizeof b);
            if (n <= 0) return 0;                 /* the other end went away */
            for (ssize_t i = 0; i < n; i++) {
                if (b[i] == '\n' || b[i] == '\r') {
                    if (inn) { in[inn] = 0; sim_board_serial_send(in); inn = 0; }
                } else if (inn < sizeof in - 1) in[inn++] = b[i];
            }
        }
        if (rand() % 1000 < 2) tgt = 3.2 + (rand() % 1000) / 1000.0 * 2.4;
        lv += (tgt - lv) * 0.003;
        w->ohm = pow(10, lv);
        w->dcv = 2.5 + 0.4 * sin(t / 9000.0) + 0.1 * sin(t / 2100.0);
        sim_board_run(&app, 10);
        char line[4200];
        while (sim_board_serial_take(line, sizeof line)) printf("%s\r\n", line);
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
}
