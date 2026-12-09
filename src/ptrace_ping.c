#define _GNU_SOURCE

#include "ptrace_ping.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/wait.h>

/*
 * Grace period (in seconds) when SIGINT/SIGTERM arrives mid-ping so we finish
 * detaching all responsive tracees without hanging on D-state processes.
 */
#define IPING_SHUTDOWN_GRACE_SEC 0.05

static void sigchld_noop(int signo)
{
    (void)signo;
}

double timespec_diff_us(const struct timespec *start, const struct timespec *end)
{
    double sec = (double)(end->tv_sec - start->tv_sec);
    double nsec = (double)(end->tv_nsec - start->tv_nsec);
    double us = (sec * 1e6) + (nsec / 1e3);
    return us >= 0.0 ? us : 0.0;
}

static struct timespec timespec_add_sec(const struct timespec *base, double sec)
{
    struct timespec out = *base;
    if (sec <= 0.0) {
        return out;
    }

    double whole = floor(sec);
    long add_sec = (long)whole;
    long add_nsec = (long)((sec - whole) * 1e9);

    out.tv_sec += add_sec;
    out.tv_nsec += add_nsec;
    if (out.tv_nsec >= 1000000000L) {
        out.tv_sec += out.tv_nsec / 1000000000L;
        out.tv_nsec %= 1000000000L;
    }
    return out;
}

static bool timespec_remaining(const struct timespec *now,
                               const struct timespec *deadline,
                               struct timespec *rem)
{
    if (now->tv_sec > deadline->tv_sec ||
        (now->tv_sec == deadline->tv_sec && now->tv_nsec >= deadline->tv_nsec)) {
        rem->tv_sec = 0;
        rem->tv_nsec = 0;
        return false;
    }

    rem->tv_sec = deadline->tv_sec - now->tv_sec;
    rem->tv_nsec = deadline->tv_nsec - now->tv_nsec;
    if (rem->tv_nsec < 0) {
        rem->tv_sec -= 1;
        rem->tv_nsec += 1000000000L;
    }
    return true;
}

static bool timespec_before(const struct timespec *a, const struct timespec *b)
{
    return (a->tv_sec < b->tv_sec) ||
           (a->tv_sec == b->tv_sec && a->tv_nsec < b->tv_nsec);
}

static bool is_group_stop_sig(int sig)
{
    return sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU;
}

void format_signal_name(int sig, char *buf, size_t len)
{
    const char *abbrev = sigabbrev_np(sig);
    if (abbrev && abbrev[0] != '\0') {
        snprintf(buf, len, "SIG%s", abbrev);
    } else {
        snprintf(buf, len, "SIG%d", sig);
    }
}

static struct tid_state *tid_state_find(struct iping_ctx *ctx, pid_t tid)
{
    for (size_t i = 0; i < ctx->tid_count; i++) {
        if (ctx->tid_states[i].tid == tid) {
            return &ctx->tid_states[i];
        }
    }
    return NULL;
}

static bool tid_is_pending_detach(struct iping_ctx *ctx, pid_t tid)
{
    struct tid_state *st = tid_state_find(ctx, tid);
    return st != NULL && st->pending_detach;
}

static void tid_set_pending_detach(struct iping_ctx *ctx, pid_t tid, bool pending)
{
    for (size_t i = 0; i < ctx->tid_count; i++) {
        if (ctx->tid_states[i].tid == tid) {
            if (!pending) {
                /* Compact out cleared entry so long-lived sessions don't grow unbounded. */
                ctx->tid_states[i] = ctx->tid_states[ctx->tid_count - 1];
                ctx->tid_count--;
            } else {
                ctx->tid_states[i].pending_detach = true;
            }
            return;
        }
    }

    if (!pending) {
        return;
    }

    if (ctx->tid_count == ctx->tid_cap) {
        size_t new_cap = ctx->tid_cap == 0 ? 16 : ctx->tid_cap * 2;
        struct tid_state *tmp = realloc(ctx->tid_states, new_cap * sizeof(*tmp));
        if (!tmp) {
            return;
        }
        ctx->tid_states = tmp;
        ctx->tid_cap = new_cap;
    }

    ctx->tid_states[ctx->tid_count].tid = tid;
    ctx->tid_states[ctx->tid_count].pending_detach = true;
    ctx->tid_count++;
}

static int compute_forward_signal(int status, bool *out_group_stopped, int *out_stop_sig)
{
    unsigned int event = (unsigned int)status >> 16;
    int sig = WSTOPSIG(status);

    if (out_group_stopped) {
        *out_group_stopped = false;
    }
    if (out_stop_sig) {
        *out_stop_sig = sig;
    }

    if (event == PTRACE_EVENT_STOP) {
        if (out_group_stopped && is_group_stop_sig(sig)) {
            *out_group_stopped = true;
        }
        return 0;
    }

    /* Real signal arrived before PTRACE_EVENT_STOP; preserve it on detach. */
    return sig;
}

static void detach_stopped_tracee(pid_t tid, int status,
                                  bool *out_group_stopped,
                                  bool *out_signal_forwarded,
                                  int *out_stop_sig)
{
    int forward_sig = compute_forward_signal(status, out_group_stopped, out_stop_sig);
    if (out_signal_forwarded) {
        *out_signal_forwarded = (forward_sig != 0);
    }
    (void)ptrace(PTRACE_DETACH, tid, 0, (void *)(long)forward_sig);
}

static void reap_pending_detaches(struct iping_ctx *ctx)
{
    size_t i = 0;
    while (i < ctx->tid_count) {
        pid_t tid = ctx->tid_states[i].tid;
        int status = 0;
        pid_t r = waitpid(tid, &status, WNOHANG | __WALL);
        if (r == tid) {
            if (WIFSTOPPED(status)) {
                detach_stopped_tracee(tid, status, NULL, NULL, NULL);
            }
            /* Remove entry by swapping with tail. */
            ctx->tid_states[i] = ctx->tid_states[ctx->tid_count - 1];
            ctx->tid_count--;
            continue;
        }
        if (r == -1 && errno == ECHILD) {
            /* Tracee no longer attached or already gone. */
            ctx->tid_states[i] = ctx->tid_states[ctx->tid_count - 1];
            ctx->tid_count--;
            continue;
        }
        i++;
    }
}

int iping_ctx_init(struct iping_ctx *ctx)
{
    memset(ctx, 0, sizeof(*ctx));

    /*
     * Install a no-op SIGCHLD handler (without SA_NOCLDSTOP) so SIGCHLD is
     * guaranteed to be queued while blocked and delivered to sigtimedwait().
     */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigchld_noop;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGCHLD, &sa, &ctx->old_sigchld_action) != 0) {
        return -1;
    }

    sigemptyset(&ctx->sigchld_mask);
    sigaddset(&ctx->sigchld_mask, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &ctx->sigchld_mask, &ctx->old_sigmask) != 0) {
        sigaction(SIGCHLD, &ctx->old_sigchld_action, NULL);
        return -1;
    }

    ctx->initialized = true;
    return 0;
}

void iping_ctx_cleanup(struct iping_ctx *ctx)
{
    if (!ctx || !ctx->initialized) {
        return;
    }

    /* Best-effort detach for any previously timed-out tracees that have since stopped. */
    reap_pending_detaches(ctx);

    /*
     * Any tracees still stuck in uninterruptible sleep (D state) will be
     * automatically detached by the kernel when iping exits because we never
     * set PTRACE_O_EXITKILL.
     */
    sigprocmask(SIG_SETMASK, &ctx->old_sigmask, NULL);
    sigaction(SIGCHLD, &ctx->old_sigchld_action, NULL);

    free(ctx->tid_states);
    ctx->tid_states = NULL;
    ctx->tid_count = 0;
    ctx->tid_cap = 0;
    ctx->initialized = false;
}

static struct ping_slot *find_slot(struct ping_slot *slots, size_t count, pid_t tid)
{
    for (size_t i = 0; i < count; i++) {
        if (slots[i].tid == tid) {
            return &slots[i];
        }
    }
    return NULL;
}

static void handle_wait_event(struct iping_ctx *ctx,
                              struct ping_slot *slots,
                              size_t count,
                              pid_t tid,
                              int status,
                              const struct timespec *t_end,
                              size_t *active_count,
                              size_t *pending_detach_in_batch)
{
    struct ping_slot *slot = find_slot(slots, count, tid);

    if (slot && slot->seized_this_round && slot->result == PING_RES_PENDING) {
        if (WIFSTOPPED(status)) {
            slot->rtt_us = timespec_diff_us(&slot->t_start, t_end);
            detach_stopped_tracee(tid, status,
                                  &slot->group_stopped,
                                  &slot->signal_forwarded,
                                  &slot->stop_sig);
            slot->seized_this_round = false;
            slot->result = PING_RES_REPLY;
            if (*active_count > 0) {
                (*active_count)--;
            }
        } else if (WIFEXITED(status) || WIFSIGNALED(status)) {
            slot->seized_this_round = false;
            slot->result = PING_RES_EXITED;
            if (*active_count > 0) {
                (*active_count)--;
            }
        }
        return;
    }

    /* Check if this is a previously timed-out pending_detach tracee waking up. */
    if (WIFSTOPPED(status)) {
        detach_stopped_tracee(tid, status, NULL, NULL, NULL);
    }
    if (tid_is_pending_detach(ctx, tid)) {
        tid_set_pending_detach(ctx, tid, false);
        if (slot && slot->was_pending_detach && *pending_detach_in_batch > 0) {
            (*pending_detach_in_batch)--;
        }
    }
}

void iping_ping_batch(struct iping_ctx *ctx,
                      struct ping_slot *slots,
                      size_t count,
                      double timeout_sec,
                      const volatile sig_atomic_t *stop_flag)
{
    if (!ctx || !slots || count == 0) {
        return;
    }

    /* Phase 0: Reap and detach any previously timed-out tracees that woke up. */
    reap_pending_detaches(ctx);

    size_t active_count = 0;
    size_t pending_detach_in_batch = 0;

    /*
     * Phase 1a: Seize every TID in the batch first. Because PTRACE_SEIZE does
     * not stop the tracee, separating seize from PTRACE_INTERRUPT minimizes
     * both pause duration and cross-thread RTT skew in multi-threaded mode.
     */
    for (size_t i = 0; i < count; i++) {
        struct ping_slot *slot = &slots[i];
        slot->rtt_us = 0.0;
        slot->result = PING_RES_PENDING;
        slot->err_no = 0;
        slot->seized_this_round = false;
        slot->was_pending_detach = false;
        slot->group_stopped = false;
        slot->signal_forwarded = false;
        slot->stop_sig = 0;

        if (stop_flag && *stop_flag) {
            slot->result = PING_RES_SKIPPED; /* Not sent; shutting down */
            continue;
        }

        if (tid_is_pending_detach(ctx, slot->tid)) {
            /* Do NOT call PTRACE_SEIZE again on a pending_detach TID. */
            slot->was_pending_detach = true;
            pending_detach_in_batch++;
            continue;
        }

        /*
         * CRITICAL SAFETY RULE: NEVER pass PTRACE_O_EXITKILL.
         * Passing 0 for options ensures tracees survive and auto-detach if iping exits.
         */
        if (ptrace(PTRACE_SEIZE, slot->tid, 0, 0) != 0) {
            int err = errno;
            slot->err_no = err;
            if (err == ESRCH) {
                slot->result = PING_RES_EXITED;
            } else if (err == EPERM) {
                slot->result = PING_RES_EPERM;
            } else {
                slot->result = PING_RES_ERROR;
            }
            continue;
        }

        slot->seized_this_round = true;
    }

    /* Phase 1b: Record t_start and issue PTRACE_INTERRUPT for each seized TID. */
    for (size_t i = 0; i < count; i++) {
        struct ping_slot *slot = &slots[i];
        if (!slot->seized_this_round) {
            continue;
        }

        clock_gettime(CLOCK_MONOTONIC, &slot->t_start);

        if (ptrace(PTRACE_INTERRUPT, slot->tid, 0, 0) != 0) {
            int err = errno;
            slot->err_no = err;
            if (err == ESRCH) {
                /* Thread vanished between PTRACE_SEIZE and PTRACE_INTERRUPT. */
                int st = 0;
                (void)waitpid(slot->tid, &st, WNOHANG | __WALL);
                slot->seized_this_round = false;
                slot->result = PING_RES_EXITED;
            } else {
                slot->result = PING_RES_ERROR;
                tid_set_pending_detach(ctx, slot->tid, true);
                slot->seized_this_round = false;
            }
            continue;
        }

        active_count++;
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    struct timespec deadline = timespec_add_sec(&now, timeout_sec);
    bool shutdown_grace_applied = false;

    /*
     * Wait for active tracees. If the entire batch consists solely of
     * pending_detach tracees (e.g. a single D-state target), also wait up to
     * timeout_sec so we immediately detach as soon as it wakes up.
     */
    bool wait_only_pending = (active_count == 0 && pending_detach_in_batch > 0 &&
                              pending_detach_in_batch == count);

    /* Phase 2: Non-blocking waitpid drain + sigtimedwait loop. */
    while (active_count > 0 || (wait_only_pending && pending_detach_in_batch > 0)) {
        for (;;) {
            int status = 0;
            pid_t r = waitpid(-1, &status, WNOHANG | __WALL);
            if (r > 0) {
                struct timespec t_end;
                clock_gettime(CLOCK_MONOTONIC, &t_end);
                handle_wait_event(ctx, slots, count, r, status, &t_end,
                                  &active_count, &pending_detach_in_batch);
                continue;
            }
            if (r < 0 && errno == EINTR) {
                continue;
            }
            break;
        }

        if (active_count == 0 && (!wait_only_pending || pending_detach_in_batch == 0)) {
            break;
        }

        clock_gettime(CLOCK_MONOTONIC, &now);

        if (stop_flag && *stop_flag) {
            if (active_count == 0) {
                /* No newly seized tracees left to detach; exit immediately. */
                break;
            }
            if (!shutdown_grace_applied) {
                struct timespec grace = timespec_add_sec(&now, IPING_SHUTDOWN_GRACE_SEC);
                if (timespec_before(&grace, &deadline)) {
                    deadline = grace;
                }
                shutdown_grace_applied = true;
            }
        }

        struct timespec rem;
        if (!timespec_remaining(&now, &deadline, &rem)) {
            break;
        }

        int sig = sigtimedwait(&ctx->sigchld_mask, NULL, &rem);
        if (sig == -1) {
            if (errno == EAGAIN) {
                /* Deadline expired: perform one final drain before timing out. */
                for (;;) {
                    int status = 0;
                    pid_t r = waitpid(-1, &status, WNOHANG | __WALL);
                    if (r > 0) {
                        struct timespec t_end;
                        clock_gettime(CLOCK_MONOTONIC, &t_end);
                        handle_wait_event(ctx, slots, count, r, status, &t_end,
                                          &active_count, &pending_detach_in_batch);
                        continue;
                    }
                    if (r < 0 && errno == EINTR) {
                        continue;
                    }
                    break;
                }
                break;
            }
            if (errno == EINTR) {
                /* SIGINT/SIGTERM arrived; loop around to apply grace detach or exit. */
                continue;
            }
            break;
        }
    }

    /* Phase 3: Finalize any remaining pending slots as timeouts. */
    for (size_t i = 0; i < count; i++) {
        struct ping_slot *slot = &slots[i];
        if (slot->result == PING_RES_PENDING) {
            slot->result = PING_RES_TIMEOUT;
            if (slot->seized_this_round) {
                tid_set_pending_detach(ctx, slot->tid, true);
                slot->seized_this_round = false;
            }
        }
    }
}
