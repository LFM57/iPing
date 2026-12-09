#ifndef IPING_PTRACE_PING_H
#define IPING_PTRACE_PING_H

#include "proc.h"

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>

enum ping_result_kind {
    PING_RES_PENDING = 0,
    PING_RES_REPLY,
    PING_RES_TIMEOUT,
    PING_RES_EXITED,
    PING_RES_EPERM,
    PING_RES_ERROR,
    PING_RES_SKIPPED,
};

struct ping_slot {
    pid_t tid;
    char name[IPING_COMM_MAX];
    struct timespec t_start;
    double rtt_us;
    enum ping_result_kind result;
    int err_no;
    bool seized_this_round;
    bool was_pending_detach;
    bool group_stopped;
    bool signal_forwarded;
    int stop_sig;
};

struct tid_state {
    pid_t tid;
    bool pending_detach;
};

struct iping_ctx {
    struct tid_state *tid_states;
    size_t tid_count;
    size_t tid_cap;
    sigset_t sigchld_mask;
    sigset_t old_sigmask;
    struct sigaction old_sigchld_action;
    bool initialized;
};

/*
 * Initialize the ptrace ping context: install a no-op SIGCHLD handler and block
 * SIGCHLD via sigprocmask() so sigtimedwait() can reliably wait for tracee stops.
 * Returns 0 on success, -1 on error.
 */
int iping_ctx_init(struct iping_ctx *ctx);

/*
 * Cleanly detach any remaining pending_detach tracees that have stopped,
 * restore signal mask/disposition, and free internal state.
 */
void iping_ctx_cleanup(struct iping_ctx *ctx);

/*
 * Ping a batch of TIDs (1 for single-PID mode, N for -a multi-threaded mode)
 * using PTRACE_SEIZE + PTRACE_INTERRUPT and a non-blocking sigtimedwait/waitpid loop.
 *
 * Caller populates slots[i].tid and slots[i].name before calling.
 * On return, each slot's result, rtt_us, and flags are populated.
 */
void iping_ping_batch(struct iping_ctx *ctx,
                      struct ping_slot *slots,
                      size_t count,
                      double timeout_sec,
                      const volatile sig_atomic_t *stop_flag);

/*
 * Helper: elapsed time between two CLOCK_MONOTONIC timestamps in microseconds.
 */
double timespec_diff_us(const struct timespec *start, const struct timespec *end);

/*
 * Format a signal number as "SIG..." into buf.
 */
void format_signal_name(int sig, char *buf, size_t len);

#endif /* IPING_PTRACE_PING_H */
