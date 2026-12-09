#define _GNU_SOURCE

#include "proc.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct proc_match {
    pid_t pid;
    char comm[IPING_COMM_MAX];
    char cmdline[IPING_CMDLINE_MAX];
};

static bool parse_positive_pid(const char *s, pid_t *out_pid)
{
    if (!s || *s == '\0') {
        return false;
    }

    for (const char *p = s; *p != '\0'; p++) {
        if (!isdigit((unsigned char)*p)) {
            return false;
        }
    }

    errno = 0;
    char *end = NULL;
    long val = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || val <= 0 || val > INT_MAX) {
        return false;
    }

    *out_pid = (pid_t)val;
    return true;
}

static int read_single_line_file(const char *path, char *buf, size_t len)
{
    if (!buf || len == 0) {
        return -1;
    }

    FILE *fp = fopen(path, "r");
    if (!fp) {
        return -1;
    }

    if (!fgets(buf, (int)len, fp)) {
        fclose(fp);
        buf[0] = '\0';
        return -1;
    }
    fclose(fp);

    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
        buf[--n] = '\0';
    }
    return 0;
}

bool proc_exists(pid_t pid)
{
    char path[64];
    struct stat st;
    snprintf(path, sizeof(path), "/proc/%d", (int)pid);
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int proc_read_comm(pid_t pid, char *buf, size_t len)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
    return read_single_line_file(path, buf, len);
}

int proc_read_thread_comm(pid_t pid, pid_t tid, char *buf, size_t len)
{
    char path[96];
    snprintf(path, sizeof(path), "/proc/%d/task/%d/comm", (int)pid, (int)tid);
    return read_single_line_file(path, buf, len);
}

int proc_read_cmdline(pid_t pid, char *buf, size_t len)
{
    if (!buf || len == 0) {
        return -1;
    }

    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);

    FILE *fp = fopen(path, "r");
    if (!fp) {
        return -1;
    }

    size_t n = fread(buf, 1, len - 1, fp);
    fclose(fp);

    if (n == 0) {
        char comm[IPING_COMM_MAX];
        if (proc_read_comm(pid, comm, sizeof(comm)) == 0) {
            snprintf(buf, len, "[%s]", comm);
            return 0;
        }
        buf[0] = '\0';
        return -1;
    }

    buf[n] = '\0';
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '\0') {
            buf[i] = ' ';
        }
    }

    while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\n')) {
        buf[--n] = '\0';
    }
    return 0;
}

static int cmp_proc_match(const void *a, const void *b)
{
    const struct proc_match *pa = (const struct proc_match *)a;
    const struct proc_match *pb = (const struct proc_match *)b;
    return (pa->pid > pb->pid) - (pa->pid < pb->pid);
}

static int cmp_thread_info(const void *a, const void *b)
{
    const struct thread_info *ta = (const struct thread_info *)a;
    const struct thread_info *tb = (const struct thread_info *)b;
    return (ta->tid > tb->tid) - (ta->tid < tb->tid);
}

int proc_resolve_target(const char *arg, pid_t self_pid,
                        pid_t *out_pid, char *out_comm, size_t comm_len)
{
    if (!arg || *arg == '\0') {
        fprintf(stderr, "iping: target process cannot be empty\n");
        return -1;
    }

    /* Check if the argument is purely numeric (PID). */
    bool all_digits = true;
    for (const char *p = arg; *p != '\0'; p++) {
        if (!isdigit((unsigned char)*p)) {
            all_digits = false;
            break;
        }
    }

    if (all_digits) {
        pid_t pid = 0;
        if (!parse_positive_pid(arg, &pid)) {
            fprintf(stderr, "iping: invalid PID '%s'\n", arg);
            return -1;
        }
        if (pid == self_pid) {
            fprintf(stderr, "iping: refusing to ping self (pid=%d)\n", (int)pid);
            return -1;
        }
        if (!proc_exists(pid) || proc_read_comm(pid, out_comm, comm_len) != 0) {
            fprintf(stderr, "iping: process %d not found\n", (int)pid);
            return -1;
        }
        *out_pid = pid;
        return 0;
    }

    /* Resolve by process name via /proc/[0-9]+/comm. */
    DIR *dir = opendir("/proc");
    if (!dir) {
        fprintf(stderr, "iping: failed to open /proc: %s\n", strerror(errno));
        return -1;
    }

    struct proc_match *matches = NULL;
    size_t count = 0;
    size_t cap = 0;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        pid_t pid = 0;
        if (!parse_positive_pid(ent->d_name, &pid)) {
            continue;
        }
        if (pid == self_pid) {
            continue;
        }

        char comm[IPING_COMM_MAX];
        if (proc_read_comm(pid, comm, sizeof(comm)) != 0) {
            continue;
        }
        if (strcmp(comm, arg) != 0) {
            continue;
        }

        if (count == cap) {
            size_t new_cap = cap == 0 ? 8 : cap * 2;
            struct proc_match *tmp = realloc(matches, new_cap * sizeof(*tmp));
            if (!tmp) {
                free(matches);
                closedir(dir);
                fprintf(stderr, "iping: out of memory\n");
                return -1;
            }
            matches = tmp;
            cap = new_cap;
        }

        matches[count].pid = pid;
        snprintf(matches[count].comm, sizeof(matches[count].comm), "%s", comm);
        if (proc_read_cmdline(pid, matches[count].cmdline, sizeof(matches[count].cmdline)) != 0) {
            snprintf(matches[count].cmdline, sizeof(matches[count].cmdline), "[%s]", comm);
        }
        count++;
    }
    closedir(dir);

    if (count == 0) {
        fprintf(stderr, "iping: no process found matching '%s'\n", arg);
        free(matches);
        return -1;
    }

    if (count > 1) {
        qsort(matches, count, sizeof(*matches), cmp_proc_match);
        fprintf(stderr, "iping: multiple processes match '%s'; specify a PID:\n", arg);
        for (size_t i = 0; i < count; i++) {
            fprintf(stderr, "  %7d  %s\n", (int)matches[i].pid, matches[i].cmdline);
        }
        free(matches);
        return -1;
    }

    *out_pid = matches[0].pid;
    snprintf(out_comm, comm_len, "%s", matches[0].comm);
    free(matches);
    return 0;
}

int proc_list_threads(pid_t pid, struct thread_info **out_threads, size_t *out_count)
{
    *out_threads = NULL;
    *out_count = 0;

    char task_path[64];
    snprintf(task_path, sizeof(task_path), "/proc/%d/task", (int)pid);

    DIR *dir = opendir(task_path);
    if (!dir) {
        return -1;
    }

    struct thread_info *threads = NULL;
    size_t count = 0;
    size_t cap = 0;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        pid_t tid = 0;
        if (!parse_positive_pid(ent->d_name, &tid)) {
            continue;
        }

        char name[IPING_COMM_MAX];
        if (proc_read_thread_comm(pid, tid, name, sizeof(name)) != 0) {
            /* Short-lived thread may have exited mid-scan; skip cleanly. */
            continue;
        }

        if (count == cap) {
            size_t new_cap = cap == 0 ? 16 : cap * 2;
            struct thread_info *tmp = realloc(threads, new_cap * sizeof(*tmp));
            if (!tmp) {
                free(threads);
                closedir(dir);
                return -1;
            }
            threads = tmp;
            cap = new_cap;
        }

        threads[count].tid = tid;
        snprintf(threads[count].name, sizeof(threads[count].name), "%s", name);
        count++;
    }
    closedir(dir);

    if (count > 1) {
        qsort(threads, count, sizeof(*threads), cmp_thread_info);
    }

    *out_threads = threads;
    *out_count = count;
    return 0;
}
