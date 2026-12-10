#ifndef IPING_UI_H
#define IPING_UI_H

#include "stats.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define IPING_EXIT_LINGER_ROUNDS 3

struct ui_ctx {
    bool all_threads;
    bool live_tui;
    bool use_color;
    bool use_utf8;
    bool tui_active;
    bool stream_header_printed;
    double interval_sec;
    double timeout_sec;
};

struct ui_round_info {
    pid_t target_pid;
    const char *target_comm;
    uint64_t seq;
    uint64_t max_count; /* 0 = infinite */
    double elapsed_sec;
    const struct rtt_stats *overall;
    const struct tid_stats_table *tid_table;
    size_t round_ok;
    size_t round_timeouts;
    double round_avg_us;
    double round_max_us;
};

/*
 * Initialize UI mode based on flags, stdout TTY status, TERM, NO_COLOR, and locale.
 */
void ui_init(struct ui_ctx *ui,
             bool all_threads,
             bool quiet,
             bool force_stream,
             double interval_sec,
             double timeout_sec);

/*
 * Enter alternate screen buffer and hide cursor when live_tui is enabled.
 */
void ui_tui_enter(struct ui_ctx *ui);

/*
 * Restore cursor and leave alternate screen buffer if currently active.
 * Safe to call multiple times.
 */
void ui_tui_leave(struct ui_ctx *ui);

/*
 * Render one monitoring round (either live ANSI table or aligned streaming output)
 * for both single-thread and multi-thread (-a) modes.
 */
void ui_render_round(struct ui_ctx *ui, const struct ui_round_info *info);

#endif /* IPING_UI_H */
