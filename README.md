# iping — Internal Ping for Linux Processes

`iping` ("Internal Ping") is a zero-dependency Linux CLI tool written in C (`-std=gnu11`) and targeted at Arch Linux. Like classic `iputils` `ping` measures network RTT via ICMP, `iping` measures real kernel-to-task scheduling and responsiveness latency for local processes (and their threads) using Linux `ptrace` interrupts (`PTRACE_SEIZE` + `PTRACE_INTERRUPT`).

## Features

- **Genuine kernel-to-task RTT:** Seizes the target without stopping (`PTRACE_SEIZE`), sends `PTRACE_INTERRUPT`, waits for the kernel stop trap, measures monotonic RTT, and detaches immediately (`PTRACE_DETACH`).
- **Safe by design:** Never sets `PTRACE_O_EXITKILL` (if `iping` exits unexpectedly, the target survives and auto-detaches cleanly). Preserves any real signals arriving at the tracee before `PTRACE_EVENT_STOP` by forwarding them on detach.
- **No hangs on `D`-state tasks:** Blocks `SIGCHLD` and uses `sigtimedwait()` + `waitpid(..., WNOHANG | __WALL)` for accurate `-W` timeouts without busy-waiting. Tracks `pending_detach` per TID so uninterruptible tasks are reaped and detached once they wake up instead of re-seized.
- **Unified live terminal table & aligned streaming:** Renders a flicker-free, in-place ANSI terminal table with inline sparklines on a TTY for both single-thread and `-a` multi-thread monitoring (respecting `NO_COLOR`), and automatically falls back to clean aligned streaming output when piped or with `-S`/`--stream`.
- **Multi-threaded batch mode (`-a`):** Re-scans `/proc/<pid>/task/` every round, handles dynamically spawned and short-lived threads gracefully (lingering exited threads dimmed briefly before hiding), and prints full `MIN/AVG/MAX/MDEV` per-thread statistics on exit.
- **Accurate online statistics:** Uses Welford's algorithm (`double`, microseconds) for `min/avg/max/mdev` and loss percentage.

## Building

Requires `gcc` (or any C11 compiler with GNU extensions), `glibc`, and Linux headers (kernel 6.x+).

```sh
make
```

Install system-wide:

```sh
sudo make PREFIX=/usr install
```

Or package on Arch Linux using the included `PKGBUILD` template (`makepkg -si`).

## Permissions on Arch Linux (Non-Root Usage)

Arch Linux ships with Yama `kernel.yama.ptrace_scope = 1` by default, which restricts unprivileged processes from attaching to non-child processes.

To run `iping` against arbitrary processes without `sudo`, grant `CAP_SYS_PTRACE` to the binary:

```sh
sudo setcap cap_sys_ptrace=ep ./iping
```

(Or for a system-wide install: `sudo setcap cap_sys_ptrace=ep /usr/bin/iping`.)

Verify capabilities:

```sh
getcap ./iping
# ./iping cap_sys_ptrace=ep
```

> **Note:** A process cannot be traced by two debuggers simultaneously. If `gdb` or `strace` is already attached to a target, `PTRACE_SEIZE` will fail with `EPERM` ("Permission denied").

## Usage

```text
Usage: iping [options] <pid | process_name>

Options:
  -c, --count <N>       Stop after sending N ping rounds (default: infinite)
  -i, --interval <sec>  Wait <sec> seconds between rounds (default: 1.0)
  -W, --timeout <sec>   Timeout per ping reply in seconds (default: 1.0)
  -a, --all-threads     Ping every thread (TID) of the target process
  -S, --stream          Force scrolling output (disable live table)
  -q, --quiet           Quiet output; print only header and final summary
  -h, --help            Show this help message and exit
  -V, --version         Show version information and exit
```

### Examples

Ping a process by PID for 5 rounds at 200ms intervals:

```sh
iping -c 5 -i 0.2 4120
```

Ping all threads of a process by name:

```sh
iping -a -c 5 firefox
```

Example live table (`-a` mode on a TTY; respects `NO_COLOR`, falls back to aligned streaming when piped or with `-S`):

```text
IPING dummy_target (pid 4120)                                    seq 10/10 · 4 threads · 0.5s
sent 47  recv 47  loss 0.0% │ min 11.04 us  avg 71.21 us  max 793.29 us  mdev 111.30 us
─────────────────────────────────────────────────────────────────────────────────────────────
TID     NAME            STATE          LAST       AVG       MAX      MDEV   LOSS  HISTORY
─────────────────────────────────────────────────────────────────────────────────────────────
4120    dummy_target    OK         96.53 us 158.48 us 793.29 us 213.10 us   0.0%  ▁▁▁▁▂▁▂▁█▁
4121    SleeperThread   OK         79.98 us  54.39 us 112.60 us  23.25 us   0.0%  ▄▄▃▃▅▃█▄▄▆
4122    BusyWorker      OK         71.32 us  72.92 us 132.65 us  24.36 us   0.0%  ▅▆▅▄▅▄█▄▃▅
4123    SpawnerThread   OK         43.59 us  31.27 us  89.83 us  21.68 us   0.0%  ▃▂▂▁▄▂█▂▃▄
4129    ShortLived      EXITED            -  20.19 us  20.19 us   0.00 us   0.0%  ▇
─────────────────────────────────────────────────────────────────────────────────────────────
interval 0.05s  timeout 1.00s │ 4 active, 1 exited (6 seen) │ Ctrl+C for summary
```

Final summary printed on exit:

```text
--- pid 4120 (dummy_target) iping statistics ---
47 pings transmitted, 47 received, 0.0% packet loss, time 502ms
rtt min/avg/max/mdev = 11.04/71.21/793.29/111.30 us

Per-thread summary (6 threads seen):
  TID      NAME             SENT  RECV   LOSS       MIN       AVG       MAX      MDEV
  4120     dummy_target       10    10   0.0%  22.10 us 158.48 us 793.29 us 213.10 us
  4121     SleeperThread      10    10   0.0%  19.10 us  54.39 us 112.60 us  23.25 us
  4122     BusyWorker         10    10   0.0%  24.45 us  72.92 us 132.65 us  24.36 us
  4123     SpawnerThread      10    10   0.0%  15.20 us  31.27 us  89.83 us  21.68 us
  4128     ShortLived          1     1   0.0%  68.87 us  68.87 us  68.87 us   0.00 us
  4129     ShortLived          1     1   0.0%  20.19 us  20.19 us  20.19 us   0.00 us
```

### Exit Codes

| Code | Meaning |
| ---- | ------- |
| `0`  | At least one reply was received. |
| `1`  | Zero replies received (100% loss / all timed out). |
| `2`  | Invalid arguments, target not found, ambiguous name, self-ping, or fatal permission error. |

## Running Tests

The test suite builds `iping` and a multi-threaded test target (`tests/dummy_target`, which enables `PR_SET_PTRACER_ANY` so tests run cleanly without root):

```sh
make test
```
