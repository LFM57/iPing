#ifndef IPING_PROC_H
#define IPING_PROC_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#define IPING_COMM_MAX 64
#define IPING_CMDLINE_MAX 256

struct thread_info {
    pid_t tid;
    char name[IPING_COMM_MAX];
};

/*
 * Check if a process directory /proc/<pid> currently exists.
 */
bool proc_exists(pid_t pid);

/*
 * Read /proc/<pid>/comm into buf (trailing newline stripped).
 * Returns 0 on success, -1 on failure.
 */
int proc_read_comm(pid_t pid, char *buf, size_t len);

/*
 * Read /proc/<pid>/task/<tid>/comm into buf (trailing newline stripped).
 * Returns 0 on success, -1 on failure.
 */
int proc_read_thread_comm(pid_t pid, pid_t tid, char *buf, size_t len);

/*
 * Read /proc/<pid>/cmdline into buf, converting NUL separators to spaces.
 * Falls back to [comm] if cmdline is empty.
 * Returns 0 on success, -1 on failure.
 */
int proc_read_cmdline(pid_t pid, char *buf, size_t len);

/*
 * Resolve a CLI target argument (numeric PID or process name via /proc/<pid>/comm).
 * Never matches self_pid, and rejects self-pinging.
 * On ambiguity (multiple processes matching name), prints matching PIDs and
 * command lines to stderr and returns -1.
 * Returns 0 on success, -1 on error (with diagnostic printed to stderr).
 */
int proc_resolve_target(const char *arg, pid_t self_pid,
                        pid_t *out_pid, char *out_comm, size_t comm_len);

/*
 * Enumerate all threads in /proc/<pid>/task/ sorted by TID ascending.
 * Caller must free(*out_threads).
 * Returns 0 on success, -1 if /proc/<pid>/task cannot be opened (e.g. target exited).
 */
int proc_list_threads(pid_t pid, struct thread_info **out_threads, size_t *out_count);

#endif /* IPING_PROC_H */
