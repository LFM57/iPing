# iping — Internal Ping for Linux Processes

`iping` ("Internal Ping") is a zero-dependency Linux CLI tool written in C (`-std=gnu11`) and targeted at Arch Linux. Like classic `iputils` `ping` measures network RTT via ICMP, `iping` measures real kernel-to-task scheduling and responsiveness latency for local processes (and their threads) using Linux `ptrace` interrupts (`PTRACE_SEIZE` + `PTRACE_INTERRUPT`).

## Features

- **Genuine kernel-to-task RTT:** Seizes the target without stopping (`PTRACE_SEIZE`), sends `PTRACE_INTERRUPT`, waits for the kernel stop trap, measures monotonic RTT, and detaches immediately (`PTRACE_DETACH`).
- **Safe by design:** Never sets `PTRACE_O_EXITKILL` (if `iping` exits unexpectedly, the target survives and auto-detaches cleanly). Preserves any real signals arriving at the tracee before `PTRACE_EVENT_STOP` by forwarding them on detach.
- **No hangs on `D`-state tasks:** Blocks `SIGCHLD` and uses `sigtimedwait()` + `waitpid(..., WNOHANG | __WALL)` for accurate `-W` timeouts without busy-waiting. Tracks `pending_detach` per TID so uninterruptible tasks are reaped and detached once they wake up instead of re-seized.
- **Multi-threaded batch mode (`-a`):** Re-scans `/proc/<pid>/task/` every round, handles dynamically spawned and short-lived threads gracefully, and prints both overall and per-thread statistics.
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

Example output (`-a` mode):

```text
IPING dummy_target (pid=4120, all-threads)
reply from pid=4120 tid=4120 (dummy_target) iping_seq=1 time=15.32 us
reply from pid=4120 tid=4121 (SleeperThread) iping_seq=1 time=19.84 us
reply from pid=4120 tid=4122 (BusyLoopThread) iping_seq=1 time=14.11 us
reply from pid=4120 tid=4123 (EphemeralWorker) iping_seq=1 time=21.05 us

--- pid 4120 (dummy_target) iping statistics ---
12 pings transmitted, 12 received, 0.0% packet loss, time 402ms
rtt min/avg/max/mdev = 13.80/17.64/24.19/3.12 us

Per-thread summary:
  TID      NAME                 SENT   RECV    LOSS          AVG          MAX
  4120     dummy_target            3      3    0.0%     15.20 us     17.40 us
  4121     SleeperThread           3      3    0.0%     19.10 us     24.19 us
  4122     BusyLoopThread          3      3    0.0%     14.45 us     16.02 us
  4123     EphemeralWorker         2      2    0.0%     20.30 us     21.05 us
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
