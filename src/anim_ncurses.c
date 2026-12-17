#include "anim_ncurses.h"

#include <ncurses.h>
#include <stdio.h>
#include <time.h>

void anim_init(anim_ctx_t *ctx, anim_style_t style, const char *label, uint64_t total_bytes) {
    if (ctx == NULL) {
        return;
    }
    ctx->style = style;
    ctx->label = (label != NULL) ? label : "Transfert";
    ctx->total_bytes = total_bytes;
    ctx->start_row = 2;
    ctx->start_col = 2;
    ctx->width = 40;
}

void anim_draw_frame(const anim_ctx_t *ctx, uint64_t transferred_bytes, double speed_kbps) {
    if (ctx == NULL) {
        return;
    }

    int max_y = 0;
    int max_x = 0;
    getmaxyx(stdscr, max_y, max_x);

    int row = ctx->start_row;
    int col = ctx->start_col;
    int bar_w = ctx->width;

    if (row + 4 >= max_y || col + bar_w + 15 >= max_x) {
        bar_w = (max_x > 25) ? (max_x - 25) : 10;
    }

    double ratio = 0.0;
    if (ctx->total_bytes > 0) {
        ratio = (double)transferred_bytes / (double)ctx->total_bytes;
    }
    if (ratio > 1.0) {
        ratio = 1.0;
    }
    if (ratio < 0.0) {
        ratio = 0.0;
    }

    int pos = (int)(ratio * (double)(bar_w - 1));
    int percent = (int)(ratio * 100.0);

    const char *sprite = (ctx->style == anim_style_sonic) ? "==>O" : "[M]";
    const char *mode_name = (ctx->style == anim_style_sonic) ? "Sonic (-z)" : "Mario (-u)";

    mvprintw(row, col, "%s | %s", mode_name, ctx->label);
    mvprintw(row + 1, col, "[");
    for (int i = 0; i < bar_w; i++) {
        if (i < pos) {
            addch((ctx->style == anim_style_sonic) ? '~' : '=');
        } else if (i == pos) {
            addstr(sprite);
            i += 2;
        } else {
            addch('.');
        }
    }
    printw("] %3d%%  (%.1f Ko/s)", percent, speed_kbps);
    clrtoeol();
    refresh();
}

void anim_run_demo(anim_style_t style, const char *label, int duration_ms) {
    const int steps = 40;
    const uint64_t fake_total = 1024U * 1024U;
    int delay_us = (duration_ms > 0) ? (duration_ms * 1000) / steps : 50000;

    anim_ctx_t ctx;
    anim_init(&ctx, style, label, fake_total);

    for (int i = 0; i <= steps; i++) {
        uint64_t done = (fake_total * (uint64_t)i) / (uint64_t)steps;
        double speed = (style == anim_style_sonic) ? 2450.0 : 820.0;
        anim_draw_frame(&ctx, done, speed);
        struct timespec ts = { delay_us / 1000000L, (delay_us % 1000000L) * 1000L }; nanosleep(&ts, NULL);
    }
}
