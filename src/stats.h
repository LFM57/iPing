#ifndef IPING_STATS_H
#define IPING_STATS_H

#include "proc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define IPING_SPARK_LEN 16

enum tid_last_state {
    TID_STATE_NEW = 0,
    TID_STATE_OK,
    TID_STATE_STOPPED,
    TID_STATE_FORWARDED,
    TID_STATE_TIMEOUT,
    TID_STATE_EXITED,
    TID_STATE_ERROR,
};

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
    double last_rtt_us;
    enum tid_last_state last_state;
    int last_sig;
    int last_errno;
    bool alive;
    uint64_t last_seen_seq;
    uint64_t exited_seq;
    double history_us[IPING_SPARK_LEN]; /* >= 0.0 for RTT, < 0.0 for timeout */
    uint8_t hist_count;
    uint8_t hist_head; /* index of oldest sample when hist_count == IPING_SPARK_LEN */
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
struct tid_stats_entry *tid_stats_find(struct tid_stats_table *t, pid_t tid);
struct tid_stats_entry *tid_stats_get_or_add(struct tid_stats_table *t,
                                             pid_t tid, const char *name);
void tid_stats_record_reply(struct tid_stats_entry *e,
                            uint64_t seq,
                            double rtt_us,
                            bool group_stopped,
                            bool signal_forwarded,
                            int stop_sig);
void tid_stats_record_timeout(struct tid_stats_entry *e, uint64_t seq);
void tid_stats_record_error(struct tid_stats_entry *e, uint64_t seq, int err_no);
void tid_stats_mark_exited(struct tid_stats_entry *e, uint64_t seq);
void tid_stats_sweep_missing(struct tid_stats_table *t, uint64_t seq);
double tid_stats_history_get(const struct tid_stats_entry *e, size_t idx);

/*
 * Format an RTT value in microseconds cleanly as "XX.XX us", "XX.XX ms", or "XX.XX s".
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
