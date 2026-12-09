#ifndef IPING_STATS_H
#define IPING_STATS_H

#include "proc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct rtt_stats {
    uint64_t sent;
    uint64_t received;
    uint64_t timeouts;
    double min_us;
    double max_us;
    double mean_us;
    double m2; /* Welford sum of squared deviations */
};

struct tid_stats_entry {
    pid_t tid;
    char name[IPING_COMM_MAX];
    struct rtt_stats stats;
};

struct tid_stats_table {
    struct tid_stats_entry *entries;
    size_t count;
    size_t cap;
};

void rtt_stats_init(struct rtt_stats *s);
void rtt_stats_record_sent(struct rtt_stats *s);
void rtt_stats_record_reply(struct rtt_stats *s, double rtt_us);
void rtt_stats_record_timeout(struct rtt_stats *s);
double rtt_stats_mdev(const struct rtt_stats *s);
double rtt_stats_loss_pct(const struct rtt_stats *s);

void tid_stats_table_init(struct tid_stats_table *t);
void tid_stats_table_free(struct tid_stats_table *t);
struct tid_stats_entry *tid_stats_get_or_add(struct tid_stats_table *t,
                                             pid_t tid, const char *name);

/*
 * Format an RTT value in microseconds cleanly as "XX.XX us" or "XX.XX ms".
 */
void format_rtt(double us, char *buf, size_t len);

/*
 * Print classic ping-style summary statistics (plus per-thread breakdown in -a mode).
 */
void stats_print_summary(pid_t pid, const char *comm,
                         const struct rtt_stats *overall,
                         double elapsed_ms,
                         bool all_threads,
                         const struct tid_stats_table *tid_table);

#endif /* IPING_STATS_H */
