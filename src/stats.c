#define _GNU_SOURCE

#include "stats.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void rtt_stats_init(struct rtt_stats *s)
{
    memset(s, 0, sizeof(*s));
    s->min_us = DBL_MAX;
}

void rtt_stats_record_sent(struct rtt_stats *s)
{
    s->sent++;
}

void rtt_stats_record_reply(struct rtt_stats *s, double rtt_us)
{
    s->received++;
    if (rtt_us < s->min_us) {
        s->min_us = rtt_us;
    }
    if (rtt_us > s->max_us) {
        s->max_us = rtt_us;
    }

    /* Welford's online algorithm for mean and variance */
    double delta = rtt_us - s->mean_us;
    s->mean_us += delta / (double)s->received;
    double delta2 = rtt_us - s->mean_us;
    s->m2 += delta * delta2;
}

void rtt_stats_record_timeout(struct rtt_stats *s)
{
    s->timeouts++;
}

double rtt_stats_mdev(const struct rtt_stats *s)
{
    if (s->received == 0) {
        return 0.0;
    }
    double var = s->m2 / (double)s->received;
    return var > 0.0 ? sqrt(var) : 0.0;
}

double rtt_stats_loss_pct(const struct rtt_stats *s)
{
    if (s->sent == 0) {
        return 0.0;
    }
    uint64_t lost = s->sent > s->received ? (s->sent - s->received) : 0;
    return ((double)lost * 100.0) / (double)s->sent;
}

void tid_stats_table_init(struct tid_stats_table *t)
{
    t->entries = NULL;
    t->count = 0;
    t->cap = 0;
}

void tid_stats_table_free(struct tid_stats_table *t)
{
    free(t->entries);
    t->entries = NULL;
    t->count = 0;
    t->cap = 0;
}

struct tid_stats_entry *tid_stats_get_or_add(struct tid_stats_table *t,
                                             pid_t tid, const char *name)
{
    for (size_t i = 0; i < t->count; i++) {
        if (t->entries[i].tid == tid) {
            if (name && name[0] != '\0') {
                snprintf(t->entries[i].name, sizeof(t->entries[i].name), "%s", name);
            }
            return &t->entries[i];
        }
    }

    if (t->count == t->cap) {
        size_t new_cap = t->cap == 0 ? 16 : t->cap * 2;
        struct tid_stats_entry *tmp = realloc(t->entries, new_cap * sizeof(*tmp));
        if (!tmp) {
            return NULL;
        }
        t->entries = tmp;
        t->cap = new_cap;
    }

    struct tid_stats_entry *e = &t->entries[t->count++];
    e->tid = tid;
    snprintf(e->name, sizeof(e->name), "%s", (name && name[0] != '\0') ? name : "?");
    rtt_stats_init(&e->stats);
    return e;
}

void format_rtt(double us, char *buf, size_t len)
{
    if (us >= 1000.0) {
        snprintf(buf, len, "%.2f ms", us / 1000.0);
    } else {
        snprintf(buf, len, "%.2f us", us);
    }
}

static int cmp_tid_stats(const void *a, const void *b)
{
    const struct tid_stats_entry *ea = (const struct tid_stats_entry *)a;
    const struct tid_stats_entry *eb = (const struct tid_stats_entry *)b;
    return (ea->tid > eb->tid) - (ea->tid < eb->tid);
}

void stats_print_summary(pid_t pid, const char *comm,
                         const struct rtt_stats *overall,
                         double elapsed_ms,
                         bool all_threads,
                         const struct tid_stats_table *tid_table)
{
    printf("\n--- pid %d (%s) iping statistics ---\n", (int)pid, comm);
    printf("%llu pings transmitted, %llu received, %.1f%% packet loss, time %.0fms\n",
           (unsigned long long)overall->sent,
           (unsigned long long)overall->received,
           rtt_stats_loss_pct(overall),
           elapsed_ms);

    if (overall->received > 0) {
        double mdev = rtt_stats_mdev(overall);
        if (overall->max_us >= 1000.0) {
            printf("rtt min/avg/max/mdev = %.3f/%.3f/%.3f/%.3f ms\n",
                   overall->min_us / 1000.0,
                   overall->mean_us / 1000.0,
                   overall->max_us / 1000.0,
                   mdev / 1000.0);
        } else {
            printf("rtt min/avg/max/mdev = %.2f/%.2f/%.2f/%.2f us\n",
                   overall->min_us,
                   overall->mean_us,
                   overall->max_us,
                   mdev);
        }
    }

    if (all_threads && tid_table && tid_table->count > 0) {
        struct tid_stats_entry *sorted = malloc(tid_table->count * sizeof(*sorted));
        const struct tid_stats_entry *arr = tid_table->entries;
        if (sorted) {
            memcpy(sorted, tid_table->entries, tid_table->count * sizeof(*sorted));
            qsort(sorted, tid_table->count, sizeof(*sorted), cmp_tid_stats);
            arr = sorted;
        }

        printf("\nPer-thread summary:\n");
        printf("  %-8s %-18s %6s %6s %7s %12s %12s\n",
               "TID", "NAME", "SENT", "RECV", "LOSS", "AVG", "MAX");
        for (size_t i = 0; i < tid_table->count; i++) {
            const struct tid_stats_entry *e = &arr[i];
            char avg_buf[32] = "-";
            char max_buf[32] = "-";
            if (e->stats.received > 0) {
                format_rtt(e->stats.mean_us, avg_buf, sizeof(avg_buf));
                format_rtt(e->stats.max_us, max_buf, sizeof(max_buf));
            }
            printf("  %-8d %-18.18s %6llu %6llu %6.1f%% %12s %12s\n",
                   (int)e->tid,
                   e->name,
                   (unsigned long long)e->stats.sent,
                   (unsigned long long)e->stats.received,
                   rtt_stats_loss_pct(&e->stats),
                   avg_buf,
                   max_buf);
        }
        free(sorted);
    }
}
