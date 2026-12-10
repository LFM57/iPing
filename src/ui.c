#define _GNU_SOURCE

#include "ui.h"

#include <langinfo.h>
#include <locale.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* ANSI SGR sequences (subtle monochrome + status accents) */
#define SGR_RESET     "\x1b[0m"
#define SGR_BOLD      "\x1b[1m"
#define SGR_DIM       "\x1b[2m"
#define SGR_RED       "\x1b[31m"
#define SGR_BOLD_RED  "\x1b[1;31m"
#define SGR_GREEN     "\x1b[32m"
#define SGR_YELLOW    "\x1b[33m"
#define SGR_CYAN      "\x1b[36m"

static const char *const SPARK_UTF8[8] = {
    "\xe2\x96\x81", /* ▁ */
    "\xe2\x96\x82", /* ▂ */
    "\xe2\x96\x83", /* ▃ */
    "\xe2\x96\x84", /* ▄ */
    "\xe2\x96\x85", /* ▅ */
    "\xe2\x96\x86", /* ▆ */
    "\xe2\x96\x87", /* ▇ */
    "\xe2\x96\x88", /* █ */
};

static const char *const SPARK_ASCII[8] = {
    ".", ":", "-", "=", "+", "*", "#", "@"
};

struct strbuf {
    char *data;
    size_t len;
    size_t cap;
};

static void sb_init(struct strbuf *sb)
{
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static void sb_free(struct strbuf *sb)
{
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static bool sb_reserve(struct strbuf *sb, size_t extra)
{
    size_t needed = sb->len + extra + 1;
    if (needed <= sb->cap) {
        return true;
    }
    size_t new_cap = sb->cap == 0 ? 4096 : sb->cap;
    while (new_cap < needed) {
        new_cap *= 2;
    }
    char *tmp = realloc(sb->data, new_cap);
    if (!tmp) {
        return false;
    }
    sb->data = tmp;
    sb->cap = new_cap;
    return true;
}

static void sb_append_mem(struct strbuf *sb, const char *s, size_t n)
{
    if (n == 0 || !sb_reserve(sb, n)) {
        return;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_append(struct strbuf *sb, const char *s)
{
    if (!s || *s == '\0') {
        return;
    }
    sb_append_mem(sb, s, strlen(s));
}

static void sb_appendf(struct strbuf *sb, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if (!sb_reserve(sb, (size_t)n)) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    sb->len += (size_t)n;
}

static void sb_append_repeat(struct strbuf *sb, const char *unit, size_t count)
{
    size_t ulen = strlen(unit);
    if (ulen == 0 || count == 0 || !sb_reserve(sb, ulen * count)) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        memcpy(sb->data + sb->len, unit, ulen);
        sb->len += ulen;
    }
    sb->data[sb->len] = '\0';
}

static const char *sgr(const struct ui_ctx *ui, const char *code)
{
    return ui->use_color ? code : "";
}

static bool detect_utf8_locale(void)
{
    /* Set only LC_CTYPE so LC_NUMERIC remains "C" (decimal point '.'). */
    setlocale(LC_CTYPE, "");
    const char *codeset = nl_langinfo(CODESET);
    if (codeset && (strcasestr(codeset, "utf-8") != NULL ||
                    strcasestr(codeset, "utf8") != NULL)) {
        return true;
    }
    return false;
}

void ui_init(struct ui_ctx *ui,
             bool all_threads,
             bool quiet,
             bool force_stream,
             double interval_sec,
             double timeout_sec)
{
    memset(ui, 0, sizeof(*ui));
    ui->all_threads = all_threads;
    ui->interval_sec = interval_sec;
    ui->timeout_sec = timeout_sec;
    ui->use_utf8 = detect_utf8_locale();

    bool is_tty = isatty(STDOUT_FILENO) == 1;
    const char *term = getenv("TERM");
    bool dumb_term = (term != NULL && strcmp(term, "dumb") == 0);
    const char *no_color = getenv("NO_COLOR");
    bool color_blocked = (no_color != NULL && no_color[0] != '\0');

    ui->live_tui = !quiet && !force_stream && is_tty && !dumb_term;
    ui->use_color = is_tty && !dumb_term && !color_blocked;
}

void ui_tui_enter(struct ui_ctx *ui)
{
    if (!ui->live_tui || ui->tui_active) {
        return;
    }
    /* Enter alternate screen buffer, hide cursor, clear screen. */
    fputs("\x1b[?1049h\x1b[?25l\x1b[2J\x1b[H", stdout);
    fflush(stdout);
    ui->tui_active = true;
}

void ui_tui_leave(struct ui_ctx *ui)
{
    if (!ui->tui_active) {
        return;
    }
    /* Reset SGR, show cursor, exit alternate screen buffer. */
    fputs("\x1b[0m\x1b[?25h\x1b[?1049l", stdout);
    fflush(stdout);
    ui->tui_active = false;
}

static void get_term_size(int *out_cols, int *out_rows)
{
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *out_cols = (int)ws.ws_col;
        *out_rows = (int)ws.ws_row;
    } else {
        *out_cols = 80;
        *out_rows = 24;
    }
}

static void format_elapsed(double sec, char *buf, size_t len)
{
    if (sec < 60.0) {
        snprintf(buf, len, "%.1fs", sec);
    } else if (sec < 3600.0) {
        unsigned long m = (unsigned long)(sec / 60.0);
        double s = sec - (double)m * 60.0;
        snprintf(buf, len, "%lum%04.1fs", m, s);
    } else {
        unsigned long h = (unsigned long)(sec / 3600.0);
        unsigned long m = (unsigned long)((sec - (double)h * 3600.0) / 60.0);
        unsigned long s = (unsigned long)(sec - (double)h * 3600.0 - (double)m * 60.0);
        snprintf(buf, len, "%luh%02lum%02lus", h, m, s);
    }
}

static void format_state_label(const struct tid_stats_entry *e, char *buf, size_t len)
{
    const char *abbrev = NULL;
    switch (e->last_state) {
    case TID_STATE_OK:
        snprintf(buf, len, "OK");
        break;
    case TID_STATE_STOPPED:
        abbrev = sigabbrev_np(e->last_sig);
        if (abbrev && abbrev[0] != '\0') {
            snprintf(buf, len, "STP:%.5s", abbrev);
        } else {
            snprintf(buf, len, "STP:%d", e->last_sig);
        }
        break;
    case TID_STATE_FORWARDED:
        abbrev = sigabbrev_np(e->last_sig);
        if (abbrev && abbrev[0] != '\0') {
            snprintf(buf, len, "FWD:%.5s", abbrev);
        } else {
            snprintf(buf, len, "FWD:%d", e->last_sig);
        }
        break;
    case TID_STATE_TIMEOUT:
        snprintf(buf, len, "TIMEOUT");
        break;
    case TID_STATE_EXITED:
        snprintf(buf, len, "EXITED");
        break;
    case TID_STATE_ERROR:
        snprintf(buf, len, "ERROR");
        break;
    case TID_STATE_NEW:
    default:
        snprintf(buf, len, "-");
        break;
    }
}

static bool is_elevated_rtt(double rtt_us, double ref_mean_us)
{
    if (rtt_us >= 1000.0) {
        return true;
    }
    if (ref_mean_us > 0.0 && rtt_us >= ref_mean_us * 3.0 && rtt_us >= 100.0) {
        return true;
    }
    return false;
}

static void append_sparkline(struct strbuf *sb,
                             const struct ui_ctx *ui,
                             const struct tid_stats_entry *e,
                             size_t width,
                             double overall_mean_us,
                             bool dimmed_row)
{
    if (width == 0) {
        return;
    }

    size_t count = e->hist_count;
    size_t start = count > width ? (count - width) : 0;
    size_t shown = count - start;

    double hi = 25.0;
    for (size_t i = start; i < count; i++) {
        double v = tid_stats_history_get(e, i);
        if (v > hi) {
            hi = v;
        }
    }

    const char *const *glyphs = ui->use_utf8 ? SPARK_UTF8 : SPARK_ASCII;
    const char *timeout_glyph = ui->use_utf8 ? "\xc3\x97" : "x"; /* × or x */

    for (size_t i = start; i < count; i++) {
        double v = tid_stats_history_get(e, i);
        if (v < 0.0) {
            if (!dimmed_row) {
                sb_append(sb, sgr(ui, SGR_BOLD_RED));
            }
            sb_append(sb, timeout_glyph);
            if (!dimmed_row) {
                sb_append(sb, sgr(ui, SGR_RESET));
            }
        } else {
            double ratio = v / hi;
            if (ratio < 0.0) {
                ratio = 0.0;
            } else if (ratio > 1.0) {
                ratio = 1.0;
            }
            int level = (int)(ratio * 7.999);
            if (level < 0) {
                level = 0;
            } else if (level > 7) {
                level = 7;
            }

            if (!dimmed_row) {
                if (is_elevated_rtt(v, overall_mean_us)) {
                    sb_append(sb, sgr(ui, SGR_YELLOW));
                } else {
                    sb_append(sb, sgr(ui, SGR_CYAN));
                }
            }
            sb_append(sb, glyphs[level]);
            if (!dimmed_row) {
                sb_append(sb, sgr(ui, SGR_RESET));
            }
        }
    }

    if (shown < width) {
        sb_append_repeat(sb, " ", width - shown);
    }
}

struct visible_row {
    const struct tid_stats_entry *entry;
};

static int cmp_visible_rows(const void *a, const void *b)
{
    const struct tid_stats_entry *ea = ((const struct visible_row *)a)->entry;
    const struct tid_stats_entry *eb = ((const struct visible_row *)b)->entry;

    /* Alive threads first. */
    if (ea->alive != eb->alive) {
        return ea->alive ? -1 : 1;
    }
    /* Among exited threads, most recently exited first. */
    if (!ea->alive && ea->exited_seq != eb->exited_seq) {
        return (ea->exited_seq < eb->exited_seq) ? 1 : -1;
    }
    /* Otherwise sort by TID ascending. */
    return (ea->tid > eb->tid) - (ea->tid < eb->tid);
}

static void render_live_tui(struct ui_ctx *ui, const struct ui_round_info *info)
{
    int cols = 80;
    int rows = 24;
    get_term_size(&cols, &rows);
    if (cols < 40) {
        cols = 40;
    }
    if (rows < 8) {
        rows = 8;
    }

    const struct tid_stats_table *tbl = info->tid_table;
    struct visible_row *vis = NULL;
    size_t vis_count = 0;
    size_t alive_count = 0;
    size_t exited_vis_count = 0;

    if (tbl && tbl->count > 0) {
        vis = malloc(tbl->count * sizeof(*vis));
        if (vis) {
            for (size_t i = 0; i < tbl->count; i++) {
                const struct tid_stats_entry *e = &tbl->entries[i];
                if (e->alive) {
                    vis[vis_count++].entry = e;
                    alive_count++;
                } else if (e->exited_seq > 0 &&
                           info->seq >= e->exited_seq &&
                           (info->seq - e->exited_seq) < IPING_EXIT_LINGER_ROUNDS) {
                    vis[vis_count++].entry = e;
                    exited_vis_count++;
                }
            }
            if (vis_count > 1) {
                qsort(vis, vis_count, sizeof(*vis), cmp_visible_rows);
            }
        }
    }

    const char *rule_ch = ui->use_utf8 ? "\xe2\x94\x80" : "-"; /* ─ or - */
    const char *vsep = ui->use_utf8 ? " \xe2\x94\x82 " : " | "; /* │ or | */
    const char *dot = ui->use_utf8 ? " \xc2\xb7 " : " | ";      /* · or | */
    const char *ellip = ui->use_utf8 ? "\xe2\x80\xa6" : "...";  /* … or ... */

    struct strbuf sb;
    sb_init(&sb);

    /* Begin synchronized update + home cursor. */
    sb_append(&sb, "\x1b[?2026h\x1b[H");

    /* --- Line 1: Title bar --- */
    char left_title[128];
    char right_meta[128];
    char elapsed_buf[32];
    format_elapsed(info->elapsed_sec, elapsed_buf, sizeof(elapsed_buf));

    snprintf(left_title, sizeof(left_title), "IPING %s (pid %d)",
             info->target_comm, (int)info->target_pid);
    size_t utf8_dots = 0;
    if (ui->all_threads) {
        utf8_dots = 2;
        if (info->max_count > 0) {
            snprintf(right_meta, sizeof(right_meta), "seq %llu/%llu%s%zu thread%s%s%s",
                     (unsigned long long)info->seq,
                     (unsigned long long)info->max_count,
                     dot,
                     alive_count, alive_count == 1 ? "" : "s",
                     dot,
                     elapsed_buf);
        } else {
            snprintf(right_meta, sizeof(right_meta), "seq %llu%s%zu thread%s%s%s",
                     (unsigned long long)info->seq,
                     dot,
                     alive_count, alive_count == 1 ? "" : "s",
                     dot,
                     elapsed_buf);
        }
    } else {
        utf8_dots = 1;
        if (info->max_count > 0) {
            snprintf(right_meta, sizeof(right_meta), "seq %llu/%llu%s%s",
                     (unsigned long long)info->seq,
                     (unsigned long long)info->max_count,
                     dot,
                     elapsed_buf);
        } else {
            snprintf(right_meta, sizeof(right_meta), "seq %llu%s%s",
                     (unsigned long long)info->seq,
                     dot,
                     elapsed_buf);
        }
    }

    /* Visual widths: each UTF-8 middle-dot adds 1 extra byte over 1 display column. */
    size_t left_vis = strlen(left_title);
    size_t right_vis = strlen(right_meta);
    if (ui->use_utf8) {
        right_vis -= utf8_dots;
    }

    sb_append(&sb, sgr(ui, SGR_BOLD));
    if ((int)left_vis > cols) {
        sb_appendf(&sb, "%.*s", cols, left_title);
    } else {
        sb_appendf(&sb, "IPING %s", info->target_comm);
        sb_append(&sb, sgr(ui, SGR_RESET));
        sb_append(&sb, sgr(ui, SGR_DIM));
        sb_appendf(&sb, " (pid %d)", (int)info->target_pid);
        if ((int)(left_vis + 2 + right_vis) <= cols) {
            sb_append_repeat(&sb, " ", (size_t)cols - left_vis - right_vis);
            sb_append(&sb, right_meta);
        }
    }
    sb_append(&sb, sgr(ui, SGR_RESET));
    sb_append(&sb, "\x1b[K\n");

    /* --- Line 2: Overall KPI strip --- */
    const struct rtt_stats *ov = info->overall;
    double ov_loss = rtt_stats_loss_pct(ov);
    char min_buf[24] = "-";
    char avg_buf[24] = "-";
    char max_buf[24] = "-";
    char mdev_buf[24] = "-";
    if (ov->received > 0) {
        format_rtt(ov->min_us, min_buf, sizeof(min_buf));
        format_rtt(ov->mean_us, avg_buf, sizeof(avg_buf));
        format_rtt(ov->max_us, max_buf, sizeof(max_buf));
        format_rtt(rtt_stats_mdev(ov), mdev_buf, sizeof(mdev_buf));
    }

    sb_appendf(&sb, "%ssent%s %llu  %srecv%s %llu  %sloss%s %s%.1f%%%s",
               sgr(ui, SGR_DIM), sgr(ui, SGR_RESET),
               (unsigned long long)ov->sent,
               sgr(ui, SGR_DIM), sgr(ui, SGR_RESET),
               (unsigned long long)ov->received,
               sgr(ui, SGR_DIM), sgr(ui, SGR_RESET),
               ov_loss > 0.0 ? sgr(ui, SGR_BOLD_RED) : "",
               ov_loss,
               ov_loss > 0.0 ? sgr(ui, SGR_RESET) : "");

    if (cols >= 84) {
        sb_appendf(&sb, "%s%s%s", sgr(ui, SGR_DIM), vsep, sgr(ui, SGR_RESET));
        sb_appendf(&sb, "%smin%s %s  %savg%s %s  %smax%s %s",
                   sgr(ui, SGR_DIM), sgr(ui, SGR_RESET), min_buf,
                   sgr(ui, SGR_DIM), sgr(ui, SGR_RESET), avg_buf,
                   sgr(ui, SGR_DIM), sgr(ui, SGR_RESET), max_buf);
        if (cols >= 104) {
            sb_appendf(&sb, "  %smdev%s %s",
                       sgr(ui, SGR_DIM), sgr(ui, SGR_RESET), mdev_buf);
        }
    }
    sb_append(&sb, "\x1b[K\n");

    /* --- Line 3: Top hairline --- */
    sb_append(&sb, sgr(ui, SGR_DIM));
    sb_append_repeat(&sb, rule_ch, (size_t)cols);
    sb_append(&sb, sgr(ui, SGR_RESET));
    sb_append(&sb, "\x1b[K\n");

    /* Determine responsive column layout.
     * Core widths:
     *   TID(7) + sp + NAME(15) + sp + [STATE(9) + sp] + LAST(9) + sp
     *   + AVG(9) + sp + MAX(9) + sp + [MDEV(9) + sp] + LOSS(6)
     * Full without sparkline = 80 cols.
     */
    bool show_state = (cols >= 70);
    bool show_mdev = (cols >= 80);
    size_t base_cols = 8 + 16 + (show_state ? 10 : 0) + 10 + 10 + 10 + (show_mdev ? 10 : 0) + 6;
    size_t spark_width = 0;
    if ((int)base_cols + 8 <= cols) {
        spark_width = (size_t)(cols - (int)base_cols - 2);
        if (spark_width > IPING_SPARK_LEN) {
            spark_width = IPING_SPARK_LEN;
        }
    }

    /* --- Line 4: Column headers --- */
    sb_append(&sb, sgr(ui, SGR_BOLD));
    sb_appendf(&sb, "%-7s %-15s ", "TID", "NAME");
    if (show_state) {
        sb_appendf(&sb, "%-9s ", "STATE");
    }
    sb_appendf(&sb, "%9s %9s %9s ", "LAST", "AVG", "MAX");
    if (show_mdev) {
        sb_appendf(&sb, "%9s ", "MDEV");
    }
    sb_appendf(&sb, "%6s", "LOSS");
    if (spark_width > 0) {
        sb_appendf(&sb, "  %-*.*s", (int)spark_width, (int)spark_width, "HISTORY");
    }
    sb_append(&sb, sgr(ui, SGR_RESET));
    sb_append(&sb, "\x1b[K\n");

    /* --- Line 5: Sub-header hairline --- */
    sb_append(&sb, sgr(ui, SGR_DIM));
    sb_append_repeat(&sb, rule_ch, (size_t)cols);
    sb_append(&sb, sgr(ui, SGR_RESET));
    sb_append(&sb, "\x1b[K\n");

    /* --- Thread rows (fit to terminal height) --- */
    /* 5 header lines + 2 footer lines = 7 fixed lines. */
    size_t avail_rows = (size_t)(rows - 7);
    if (avail_rows == 0) {
        avail_rows = 1;
    }

    size_t show_count = vis_count;
    size_t hidden_count = 0;
    if (vis_count > avail_rows) {
        show_count = avail_rows > 1 ? (avail_rows - 1) : 1;
        hidden_count = vis_count - show_count;
    }

    for (size_t i = 0; i < show_count; i++) {
        const struct tid_stats_entry *e = vis[i].entry;
        bool dimmed = !e->alive;
        bool is_main = (e->tid == info->target_pid);

        char state_buf[16];
        char last_buf[24] = "-";
        char avg_buf[24] = "-";
        char max_buf[24] = "-";
        char mdev_buf[24] = "-";
        char loss_buf[16];

        format_state_label(e, state_buf, sizeof(state_buf));
        if (e->last_state == TID_STATE_OK ||
            e->last_state == TID_STATE_STOPPED ||
            e->last_state == TID_STATE_FORWARDED) {
            format_rtt(e->last_rtt_us, last_buf, sizeof(last_buf));
        }
        if (e->stats.received > 0) {
            format_rtt(e->stats.mean_us, avg_buf, sizeof(avg_buf));
            format_rtt(e->stats.max_us, max_buf, sizeof(max_buf));
            format_rtt(rtt_stats_mdev(&e->stats), mdev_buf, sizeof(mdev_buf));
        }
        double loss = rtt_stats_loss_pct(&e->stats);
        snprintf(loss_buf, sizeof(loss_buf), "%.1f%%", loss);

        if (dimmed) {
            sb_append(&sb, sgr(ui, SGR_DIM));
        }

        /* TID + NAME */
        if (!dimmed && is_main) {
            sb_append(&sb, sgr(ui, SGR_BOLD));
            sb_appendf(&sb, "%-7d %-15.15s", (int)e->tid, e->name);
            sb_append(&sb, sgr(ui, SGR_RESET));
            sb_append(&sb, " ");
        } else {
            sb_appendf(&sb, "%-7d %-15.15s ", (int)e->tid, e->name);
        }

        /* STATE */
        if (show_state) {
            if (!dimmed) {
                const char *st_sgr = "";
                if (e->last_state == TID_STATE_OK) {
                    st_sgr = sgr(ui, SGR_GREEN);
                } else if (e->last_state == TID_STATE_STOPPED ||
                           e->last_state == TID_STATE_FORWARDED) {
                    st_sgr = sgr(ui, SGR_YELLOW);
                } else if (e->last_state == TID_STATE_TIMEOUT ||
                           e->last_state == TID_STATE_ERROR) {
                    st_sgr = sgr(ui, SGR_BOLD_RED);
                }
                sb_append(&sb, st_sgr);
                sb_appendf(&sb, "%-9.9s", state_buf);
                if (st_sgr[0] != '\0') {
                    sb_append(&sb, sgr(ui, SGR_RESET));
                }
                sb_append(&sb, " ");
            } else {
                sb_appendf(&sb, "%-9.9s ", state_buf);
            }
        }

        /* LAST */
        if (!dimmed && e->last_state == TID_STATE_TIMEOUT) {
            sb_appendf(&sb, "%s%9s%s ", sgr(ui, SGR_RED), last_buf, sgr(ui, SGR_RESET));
        } else if (!dimmed &&
                   (e->last_state == TID_STATE_OK ||
                    e->last_state == TID_STATE_STOPPED ||
                    e->last_state == TID_STATE_FORWARDED) &&
                   is_elevated_rtt(e->last_rtt_us, ov->mean_us)) {
            sb_appendf(&sb, "%s%9s%s ", sgr(ui, SGR_YELLOW), last_buf, sgr(ui, SGR_RESET));
        } else {
            sb_appendf(&sb, "%9s ", last_buf);
        }

        /* AVG, MAX, [MDEV] */
        sb_appendf(&sb, "%9s %9s ", avg_buf, max_buf);
        if (show_mdev) {
            sb_appendf(&sb, "%9s ", mdev_buf);
        }

        /* LOSS */
        if (!dimmed && loss > 0.0) {
            sb_appendf(&sb, "%s%6s%s", sgr(ui, SGR_BOLD_RED), loss_buf, sgr(ui, SGR_RESET));
        } else {
            sb_appendf(&sb, "%6s", loss_buf);
        }

        /* HISTORY sparkline */
        if (spark_width > 0) {
            sb_append(&sb, "  ");
            append_sparkline(&sb, ui, e, spark_width, ov->mean_us, dimmed);
        }

        sb_append(&sb, sgr(ui, SGR_RESET));
        sb_append(&sb, "\x1b[K\n");
    }

    if (hidden_count > 0) {
        char more_buf[128];
        if (cols >= 60) {
            snprintf(more_buf, sizeof(more_buf),
                     "%s +%zu more thread%s (increase terminal height to view all)",
                     ellip, hidden_count, hidden_count == 1 ? "" : "s");
        } else {
            snprintf(more_buf, sizeof(more_buf),
                     "%s +%zu more thread%s",
                     ellip, hidden_count, hidden_count == 1 ? "" : "s");
        }
        sb_appendf(&sb, "%s%s%s\x1b[K\n",
                   sgr(ui, SGR_DIM), more_buf, sgr(ui, SGR_RESET));
    }

    /* --- Footer hairline + status strip --- */
    sb_append(&sb, sgr(ui, SGR_DIM));
    sb_append_repeat(&sb, rule_ch, (size_t)cols);
    sb_append(&sb, sgr(ui, SGR_RESET));
    sb_append(&sb, "\x1b[K\n");

    char footer[256];
    size_t total_seen = tbl ? tbl->count : 0;
    if (!ui->all_threads) {
        if (cols >= 72) {
            snprintf(footer, sizeof(footer),
                     "interval %.2fs  timeout %.2fs%ssingle-thread%sCtrl+C for summary",
                     ui->interval_sec, ui->timeout_sec,
                     vsep, vsep);
        } else {
            snprintf(footer, sizeof(footer),
                     "i=%.2fs W=%.2fs%s1 thread%sCtrl+C",
                     ui->interval_sec, ui->timeout_sec,
                     vsep, vsep);
        }
    } else if (cols >= 78) {
        if (exited_vis_count > 0) {
            snprintf(footer, sizeof(footer),
                     "interval %.2fs  timeout %.2fs%s%zu active, %zu exited (%zu seen)%sCtrl+C for summary",
                     ui->interval_sec, ui->timeout_sec,
                     vsep,
                     alive_count, exited_vis_count, total_seen,
                     vsep);
        } else if (total_seen > alive_count) {
            snprintf(footer, sizeof(footer),
                     "interval %.2fs  timeout %.2fs%s%zu active (%zu seen)%sCtrl+C for summary",
                     ui->interval_sec, ui->timeout_sec,
                     vsep,
                     alive_count, total_seen,
                     vsep);
        } else {
            snprintf(footer, sizeof(footer),
                     "interval %.2fs  timeout %.2fs%s%zu active%sCtrl+C for summary",
                     ui->interval_sec, ui->timeout_sec,
                     vsep,
                     alive_count,
                     vsep);
        }
    } else {
        snprintf(footer, sizeof(footer),
                 "i=%.2fs W=%.2fs%s%zu/%zu active%sCtrl+C",
                 ui->interval_sec, ui->timeout_sec,
                 vsep,
                 alive_count, total_seen,
                 vsep);
    }

    sb_append(&sb, sgr(ui, SGR_DIM));
    sb_append(&sb, footer);
    sb_append(&sb, sgr(ui, SGR_RESET));
    /* Clear rest of line and any leftover lines below from taller previous frames. */
    sb_append(&sb, "\x1b[K\x1b[J");

    /* End synchronized update. */
    sb_append(&sb, "\x1b[?2026l");

    if (sb.data && sb.len > 0) {
        fwrite(sb.data, 1, sb.len, stdout);
        fflush(stdout);
    }

    sb_free(&sb);
    free(vis);
}

static const char *state_sgr(const struct ui_ctx *ui, enum tid_last_state st)
{
    switch (st) {
    case TID_STATE_OK:
        return sgr(ui, SGR_GREEN);
    case TID_STATE_STOPPED:
    case TID_STATE_FORWARDED:
        return sgr(ui, SGR_YELLOW);
    case TID_STATE_TIMEOUT:
    case TID_STATE_ERROR:
        return sgr(ui, SGR_BOLD_RED);
    case TID_STATE_EXITED:
        return sgr(ui, SGR_DIM);
    case TID_STATE_NEW:
    default:
        return "";
    }
}

static void print_stream_entry_cols(const struct ui_ctx *ui,
                                    const struct tid_stats_entry *e,
                                    double ref_mean_us)
{
    bool dimmed = !e->alive;
    char state_buf[16];
    char last_buf[24] = "-";
    char t_avg[24] = "-";
    char t_max[24] = "-";
    char t_mdev[24] = "-";
    char loss_buf[16];

    format_state_label(e, state_buf, sizeof(state_buf));
    if (e->last_state == TID_STATE_OK ||
        e->last_state == TID_STATE_STOPPED ||
        e->last_state == TID_STATE_FORWARDED) {
        format_rtt(e->last_rtt_us, last_buf, sizeof(last_buf));
    }
    if (e->stats.received > 0) {
        format_rtt(e->stats.mean_us, t_avg, sizeof(t_avg));
        format_rtt(e->stats.max_us, t_max, sizeof(t_max));
        format_rtt(rtt_stats_mdev(&e->stats), t_mdev, sizeof(t_mdev));
    }
    double loss = rtt_stats_loss_pct(&e->stats);
    snprintf(loss_buf, sizeof(loss_buf), "%.1f%%", loss);

    if (dimmed) {
        printf("%s%-7d %-15.15s %-9.9s %9s %9s %9s %9s %6s%s\n",
               sgr(ui, SGR_DIM),
               (int)e->tid,
               e->name,
               state_buf,
               last_buf,
               t_avg,
               t_max,
               t_mdev,
               loss_buf,
               sgr(ui, SGR_RESET));
        return;
    }

    const char *st_col = state_sgr(ui, e->last_state);
    const char *st_rst = st_col[0] != '\0' ? sgr(ui, SGR_RESET) : "";

    const char *last_col = "";
    if (e->last_state == TID_STATE_TIMEOUT) {
        last_col = sgr(ui, SGR_RED);
    } else if ((e->last_state == TID_STATE_OK ||
                e->last_state == TID_STATE_STOPPED ||
                e->last_state == TID_STATE_FORWARDED) &&
               is_elevated_rtt(e->last_rtt_us, ref_mean_us)) {
        last_col = sgr(ui, SGR_YELLOW);
    }
    const char *last_rst = last_col[0] != '\0' ? sgr(ui, SGR_RESET) : "";

    const char *loss_col = loss > 0.0 ? sgr(ui, SGR_BOLD_RED) : "";
    const char *loss_rst = loss_col[0] != '\0' ? sgr(ui, SGR_RESET) : "";

    printf("%-7d %-15.15s %s%-9.9s%s %s%9s%s %9s %9s %9s %s%6s%s\n",
           (int)e->tid,
           e->name,
           st_col, state_buf, st_rst,
           last_col, last_buf, last_rst,
           t_avg,
           t_max,
           t_mdev,
           loss_col, loss_buf, loss_rst);
}

static void render_stream_single_round(struct ui_ctx *ui, const struct ui_round_info *info)
{
    const struct tid_stats_table *tbl = info->tid_table;
    if (!tbl || tbl->count == 0) {
        return;
    }

    if (!ui->stream_header_printed) {
        printf("%s  %5s  %-7s %-15s %-9s %9s %9s %9s %9s %6s%s\n",
               sgr(ui, SGR_DIM),
               "SEQ", "TID", "NAME", "STATE", "LAST", "AVG", "MAX", "MDEV", "LOSS",
               sgr(ui, SGR_RESET));
        ui->stream_header_printed = true;
    }

    const struct tid_stats_entry *e = &tbl->entries[0];
    printf("  %5llu  ", (unsigned long long)info->seq);
    print_stream_entry_cols(ui, e, info->overall->mean_us);
}

static void render_stream_multithread_round(const struct ui_ctx *ui, const struct ui_round_info *info)
{
    const struct tid_stats_table *tbl = info->tid_table;
    struct visible_row *vis = NULL;
    size_t vis_count = 0;
    size_t alive_count = 0;

    if (tbl && tbl->count > 0) {
        vis = malloc(tbl->count * sizeof(*vis));
        if (vis) {
            for (size_t i = 0; i < tbl->count; i++) {
                const struct tid_stats_entry *e = &tbl->entries[i];
                if (e->alive) {
                    vis[vis_count++].entry = e;
                    alive_count++;
                } else if (e->exited_seq == info->seq) {
                    /* Show threads that exited in this exact round once. */
                    vis[vis_count++].entry = e;
                }
            }
            if (vis_count > 1) {
                qsort(vis, vis_count, sizeof(*vis), cmp_visible_rows);
            }
        }
    }

    char avg_buf[24] = "-";
    char max_buf[24] = "-";
    if (info->round_ok > 0) {
        format_rtt(info->round_avg_us, avg_buf, sizeof(avg_buf));
        format_rtt(info->round_max_us, max_buf, sizeof(max_buf));
    }

    printf("\n%s[seq=%llu  threads=%zu  ok=%zu  timeout=%zu  avg=%s  max=%s]%s\n",
           sgr(ui, SGR_BOLD),
           (unsigned long long)info->seq,
           alive_count,
           info->round_ok,
           info->round_timeouts,
           avg_buf,
           max_buf,
           sgr(ui, SGR_RESET));

    printf("%s  %-7s %-15s %-9s %9s %9s %9s %9s %6s%s\n",
           sgr(ui, SGR_DIM),
           "TID", "NAME", "STATE", "LAST", "AVG", "MAX", "MDEV", "LOSS",
           sgr(ui, SGR_RESET));

    for (size_t i = 0; i < vis_count; i++) {
        printf("  ");
        print_stream_entry_cols(ui, vis[i].entry, info->overall->mean_us);
    }

    free(vis);
}

void ui_render_round(struct ui_ctx *ui, const struct ui_round_info *info)
{
    if (ui->live_tui) {
        render_live_tui(ui, info);
    } else if (ui->all_threads) {
        render_stream_multithread_round(ui, info);
    } else {
        render_stream_single_round(ui, info);
    }
}
