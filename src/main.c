#define _GNU_SOURCE

#include "proc.h"
#include "ptrace_ping.h"
#include "stats.h"

#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define IPING_VERSION "0.1.0"

static volatile sig_atomic_t g_stop = 0;

static void handle_stop_signal(int signo)
{
    (void)signo;
    g_stop = 1;
}

static void print_usage(FILE *stream)
{
    fprintf(stream,
            "Usage: iping [options] <pid | process_name>\n"
            "\n"
            "Ping a local Linux process (or all of its threads) using ptrace interrupts\n"
            "(PTRACE_SEIZE + PTRACE_INTERRUPT) to measure kernel-to-task responsiveness.\n"
            "\n"
            "Options:\n"
            "  -c, --count <N>       Stop after sending N ping rounds (default: infinite)\n"
            "  -i, --interval <sec>  Wait <sec> seconds between rounds (default: 1.0)\n"
            "  -W, --timeout <sec>   Timeout per ping reply in seconds (default: 1.0)\n"
            "  -a, --all-threads     Ping every thread (TID) of the target process\n"
            "  -q, --quiet           Quiet output; print only header and final summary\n"
            "  -h, --help            Show this help message and exit\n"
            "  -V, --version         Show version information and exit\n");
}

static bool parse_count_arg(const char *s, uint64_t *out)
{
    if (!s || *s == '\0' || *s == '-') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long val = strtoull(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || val == 0) {
        return false;
    }
    *out = (uint64_t)val;
    return true;
}

static bool parse_double_arg(const char *s, double *out, bool allow_zero)
{
    if (!s || *s == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    double val = strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0' || !isfinite(val)) {
        return false;
    }
    if (allow_zero ? (val < 0.0) : (val <= 0.0)) {
        return false;
    }
    *out = val;
    return true;
}

static void sleep_until_next_round(const struct timespec *round_start, double interval_sec)
{
    if (interval_sec <= 0.0 || g_stop) {
        return;
    }

    double whole = floor(interval_sec);
    struct timespec target = *round_start;
    target.tv_sec += (long)whole;
    target.tv_nsec += (long)((interval_sec - whole) * 1e9);
    if (target.tv_nsec >= 1000000000L) {
        target.tv_sec += target.tv_nsec / 1000000000L;
        target.tv_nsec %= 1000000000L;
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec > target.tv_sec ||
        (now.tv_sec == target.tv_sec && now.tv_nsec >= target.tv_nsec)) {
        return;
    }

    while (!g_stop) {
        int rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target, NULL);
        if (rc == 0) {
            break;
        }
        if (rc == EINTR) {
            if (g_stop) {
                break;
            }
            continue;
        }
        break;
    }
}

int main(int argc, char **argv)
{
    uint64_t count = 0; /* 0 = infinite */
    double interval_sec = 1.0;
    double timeout_sec = 1.0;
    bool all_threads = false;
    bool quiet = false;

    static const struct option long_opts[] = {
        { "count",       required_argument, NULL, 'c' },
        { "interval",    required_argument, NULL, 'i' },
        { "timeout",     required_argument, NULL, 'W' },
        { "all-threads", no_argument,       NULL, 'a' },
        { "quiet",       no_argument,       NULL, 'q' },
        { "help",        no_argument,       NULL, 'h' },
        { "version",     no_argument,       NULL, 'V' },
        { NULL,          0,                 NULL,  0  }
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "c:i:W:aqhV", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'c':
            if (!parse_count_arg(optarg, &count)) {
                fprintf(stderr, "iping: invalid count '%s' (must be a positive integer)\n", optarg);
                return 2;
            }
            break;
        case 'i':
            if (!parse_double_arg(optarg, &interval_sec, true)) {
                fprintf(stderr, "iping: invalid interval '%s' (must be >= 0)\n", optarg);
                return 2;
            }
            break;
        case 'W':
            if (!parse_double_arg(optarg, &timeout_sec, false)) {
                fprintf(stderr, "iping: invalid timeout '%s' (must be > 0)\n", optarg);
                return 2;
            }
            break;
        case 'a':
            all_threads = true;
            break;
        case 'q':
            quiet = true;
            break;
        case 'h':
            print_usage(stdout);
            return 0;
        case 'V':
            printf("iping %s\n", IPING_VERSION);
            return 0;
        default:
            print_usage(stderr);
            return 2;
        }
    }

    if (optind >= argc) {
        fprintf(stderr, "iping: missing target <pid | process_name>\n");
        print_usage(stderr);
        return 2;
    }
    if (optind + 1 < argc) {
        fprintf(stderr, "iping: unexpected extra argument '%s'\n", argv[optind + 1]);
        print_usage(stderr);
        return 2;
    }

    const char *target_arg = argv[optind];
    pid_t target_pid = 0;
    char target_comm[IPING_COMM_MAX];
    if (proc_resolve_target(target_arg, getpid(), &target_pid,
                            target_comm, sizeof(target_comm)) != 0) {
        return 2;
    }

    /* Line-buffer stdout so output appears promptly even when piped. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* Install SIGINT/SIGTERM handlers without SA_RESTART so waits wake immediately. */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_stop_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) != 0 || sigaction(SIGTERM, &sa, NULL) != 0) {
        perror("iping: sigaction");
        return 2;
    }

    struct iping_ctx ctx;
    if (iping_ctx_init(&ctx) != 0) {
        perror("iping: failed to initialize signal mask");
        return 2;
    }

    struct rtt_stats overall;
    rtt_stats_init(&overall);

    struct tid_stats_table tid_table;
    tid_stats_table_init(&tid_table);

    if (all_threads) {
        printf("IPING %s (pid=%d, all-threads)\n", target_comm, (int)target_pid);
    } else {
        printf("IPING %s (pid=%d)\n", target_comm, (int)target_pid);
    }

    struct timespec t_session_start;
    clock_gettime(CLOCK_MONOTONIC, &t_session_start);

    bool fatal_perm_error = false;
    bool target_exited = false;

    for (uint64_t seq = 1; !g_stop && (count == 0 || seq <= count); seq++) {
        struct timespec t_round_start;
        clock_gettime(CLOCK_MONOTONIC, &t_round_start);

        struct ping_slot *slots = NULL;
        size_t n_slots = 0;

        if (all_threads) {
            struct thread_info *threads = NULL;
            size_t n_threads = 0;
            if (proc_list_threads(target_pid, &threads, &n_threads) != 0) {
                int err = errno;
                if (err == EPERM || err == EACCES) {
                    fprintf(stderr, "iping: cannot read /proc/%d/task: %s\n",
                            (int)target_pid, strerror(err));
                    fatal_perm_error = true;
                } else {
                    fprintf(stderr, "iping: target pid=%d (%s) exited\n",
                            (int)target_pid, target_comm);
                    target_exited = true;
                }
                break;
            }
            if (n_threads == 0) {
                fprintf(stderr, "iping: target pid=%d (%s) exited\n",
                        (int)target_pid, target_comm);
                free(threads);
                target_exited = true;
                break;
            }

            slots = calloc(n_threads, sizeof(*slots));
            if (!slots) {
                fprintf(stderr, "iping: out of memory\n");
                free(threads);
                break;
            }
            for (size_t i = 0; i < n_threads; i++) {
                slots[i].tid = threads[i].tid;
                snprintf(slots[i].name, sizeof(slots[i].name), "%s", threads[i].name);
            }
            n_slots = n_threads;
            free(threads);
        } else {
            /* Keep comm up-to-date in case the process renamed itself. */
            char latest_comm[IPING_COMM_MAX];
            if (proc_read_comm(target_pid, latest_comm, sizeof(latest_comm)) == 0) {
                snprintf(target_comm, sizeof(target_comm), "%s", latest_comm);
            }

            slots = calloc(1, sizeof(*slots));
            if (!slots) {
                fprintf(stderr, "iping: out of memory\n");
                break;
            }
            slots[0].tid = target_pid;
            snprintf(slots[0].name, sizeof(slots[0].name), "%s", target_comm);
            n_slots = 1;
        }

        iping_ping_batch(&ctx, slots, n_slots, timeout_sec, &g_stop);

        size_t exited_in_batch = 0;
        for (size_t i = 0; i < n_slots; i++) {
            const struct ping_slot *slot = &slots[i];

            switch (slot->result) {
            case PING_RES_REPLY: {
                rtt_stats_record_sent(&overall);
                rtt_stats_record_reply(&overall, slot->rtt_us);
                if (all_threads) {
                    struct tid_stats_entry *te =
                        tid_stats_get_or_add(&tid_table, slot->tid, slot->name);
                    if (te) {
                        rtt_stats_record_sent(&te->stats);
                        rtt_stats_record_reply(&te->stats, slot->rtt_us);
                    }
                }
                if (!quiet) {
                    char rtt_buf[32];
                    char suffix[64] = "";
                    format_rtt(slot->rtt_us, rtt_buf, sizeof(rtt_buf));
                    if (slot->group_stopped) {
                        char sig_buf[24];
                        format_signal_name(slot->stop_sig, sig_buf, sizeof(sig_buf));
                        snprintf(suffix, sizeof(suffix), " [stopped: %s]", sig_buf);
                    } else if (slot->signal_forwarded) {
                        char sig_buf[24];
                        format_signal_name(slot->stop_sig, sig_buf, sizeof(sig_buf));
                        snprintf(suffix, sizeof(suffix), " [forwarded: %s]", sig_buf);
                    }

                    if (all_threads) {
                        printf("reply from pid=%d tid=%d (%s) iping_seq=%llu time=%s%s\n",
                               (int)target_pid, (int)slot->tid, slot->name,
                               (unsigned long long)seq, rtt_buf, suffix);
                    } else {
                        printf("reply from pid=%d (%s) iping_seq=%llu time=%s%s\n",
                               (int)target_pid, slot->name,
                               (unsigned long long)seq, rtt_buf, suffix);
                    }
                }
                break;
            }
            case PING_RES_TIMEOUT:
                rtt_stats_record_sent(&overall);
                rtt_stats_record_timeout(&overall);
                if (all_threads) {
                    struct tid_stats_entry *te =
                        tid_stats_get_or_add(&tid_table, slot->tid, slot->name);
                    if (te) {
                        rtt_stats_record_sent(&te->stats);
                        rtt_stats_record_timeout(&te->stats);
                    }
                }
                if (!quiet) {
                    printf("Request timeout for tid=%d iping_seq=%llu\n",
                           (int)slot->tid, (unsigned long long)seq);
                }
                break;
            case PING_RES_EPERM:
                fprintf(stderr,
                        "iping: cannot seize pid=%d tid=%d: Permission denied "
                        "(another debugger may be attached, or grant CAP_SYS_PTRACE "
                        "via 'sudo setcap cap_sys_ptrace=ep iping')\n",
                        (int)target_pid, (int)slot->tid);
                fatal_perm_error = true;
                break;
            case PING_RES_EXITED:
                exited_in_batch++;
                if (!all_threads) {
                    fprintf(stderr, "iping: target pid=%d (%s) exited\n",
                            (int)target_pid, target_comm);
                    target_exited = true;
                }
                break;
            case PING_RES_ERROR:
                fprintf(stderr, "iping: ptrace error on tid=%d: %s\n",
                        (int)slot->tid, strerror(slot->err_no));
                break;
            case PING_RES_SKIPPED:
            case PING_RES_PENDING:
                break;
            }

            if (fatal_perm_error || target_exited) {
                break;
            }
        }

        if (all_threads && !fatal_perm_error && !target_exited &&
            exited_in_batch == n_slots && !proc_exists(target_pid)) {
            fprintf(stderr, "iping: target pid=%d (%s) exited\n",
                    (int)target_pid, target_comm);
            target_exited = true;
        }

        free(slots);

        if (fatal_perm_error || target_exited || g_stop) {
            break;
        }
        if (count > 0 && seq >= count) {
            break;
        }

        sleep_until_next_round(&t_round_start, interval_sec);
    }

    iping_ctx_cleanup(&ctx);

    if (fatal_perm_error && overall.sent == 0) {
        tid_stats_table_free(&tid_table);
        return 2;
    }

    struct timespec t_session_end;
    clock_gettime(CLOCK_MONOTONIC, &t_session_end);
    double elapsed_ms = timespec_diff_us(&t_session_start, &t_session_end) / 1000.0;

    stats_print_summary(target_pid, target_comm, &overall, elapsed_ms,
                        all_threads, &tid_table);

    tid_stats_table_free(&tid_table);

    if (fatal_perm_error) {
        return 2;
    }
    return overall.received > 0 ? 0 : 1;
}
