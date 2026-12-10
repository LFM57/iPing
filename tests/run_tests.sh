#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IPING="$ROOT_DIR/iping"
TARGET="$ROOT_DIR/tests/dummy_target"

PIDS_TO_CLEAN=()
cleanup() {
    for pid in "${PIDS_TO_CLEAN[@]:-}"; do
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            kill -CONT "$pid" 2>/dev/null || true
            kill -TERM "$pid" 2>/dev/null || true
            wait "$pid" 2>/dev/null || true
        fi
    done
}
trap cleanup EXIT

pass() {
    printf '[PASS] %s\n' "$1"
}

fail() {
    printf '[FAIL] %s\n' "$1" >&2
    exit 1
}

read_proc_state() {
    local pid="$1"
    awk -F') ' '{print substr($2, 1, 1)}' "/proc/$pid/stat"
}

start_target() {
    local lifetime="${1:-}"
    local ready_file
    ready_file="$(mktemp)"
    if [[ -n "$lifetime" ]]; then
        "$TARGET" "$lifetime" >"$ready_file" &
    else
        "$TARGET" >"$ready_file" &
    fi
    local pid=$!
    PIDS_TO_CLEAN+=("$pid")

    local waited=0
    while ! grep -q '^READY ' "$ready_file" 2>/dev/null; do
        sleep 0.02
        waited=$((waited + 1))
        if (( waited > 100 )); then
            rm -f "$ready_file"
            fail "dummy_target did not become ready"
        fi
    done
    rm -f "$ready_file"
    echo "$pid"
}

stop_target() {
    local pid="$1"
    kill -CONT "$pid" 2>/dev/null || true
    kill -TERM "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
}

# Ensure binaries exist
[[ -x "$IPING" ]] || fail "iping binary not found at $IPING"
[[ -x "$TARGET" ]] || fail "dummy_target binary not found at $TARGET"

# 1. CLI help, version, and invalid arguments
"$IPING" --version | grep -q '^iping ' || fail "--version output unexpected"
"$IPING" --help | grep -q 'Usage: iping' || fail "--help output unexpected"

set +e
"$IPING" -c 0 1 >/dev/null 2>&1
rc=$?
set -e
[[ "$rc" -eq 2 ]] || fail "expected exit 2 for invalid -c 0, got $rc"

set +e
"$IPING" -W -1 1 >/dev/null 2>&1
rc=$?
set -e
[[ "$rc" -eq 2 ]] || fail "expected exit 2 for invalid -W -1, got $rc"

set +e
"$IPING" 99999999 >/dev/null 2>&1
rc=$?
set -e
[[ "$rc" -eq 2 ]] || fail "expected exit 2 for nonexistent PID, got $rc"
pass "CLI flags, help/version, and invalid argument exit codes"

# 2. Single-PID pinging + statistics output (piped aligned stream)
pid1="$(start_target)"
out="$("$IPING" -c 5 -i 0.05 "$pid1")"
echo "$out" | grep -q "^IPING dummy_target (pid=$pid1)" || fail "missing header in single-PID mode"
echo "$out" | grep -q "SEQ  TID .*NAME .*STATE .*LAST .*AVG .*MAX .*MDEV .*LOSS" || fail "missing aligned column header in single-PID mode"
echo "$out" | grep -qE "^[[:space:]]+5[[:space:]]+$pid1[[:space:]]+dummy_target[[:space:]]+OK" || fail "missing seq=5 aligned row"
echo "$out" | grep -q "5 pings transmitted, 5 received, 0.0% packet loss" || fail "missing summary counts"
echo "$out" | grep -q "rtt min/avg/max/mdev =" || fail "missing RTT summary"
pass "Single-PID pinging and aligned streaming output"

# 3. Quiet mode (-q)
out_q="$("$IPING" -q -c 3 -i 0.03 "$pid1")"
echo "$out_q" | grep -q "^IPING dummy_target (pid=$pid1)" || fail "missing header in quiet mode"
echo "$out_q" | grep -q "3 pings transmitted, 3 received" || fail "missing summary in quiet mode"
if echo "$out_q" | grep -q "SEQ  TID"; then
    fail "quiet mode printed per-round table output"
fi
pass "Quiet mode (-q)"

# 4. Process-name resolution (unique match)
out_name="$("$IPING" -c 3 -i 0.03 dummy_target)"
echo "$out_name" | grep -qE "^[[:space:]]+3[[:space:]]+$pid1[[:space:]]+dummy_target[[:space:]]+OK" || fail "process-name resolution failed"
pass "Process-name resolution (single match)"

# 5. Multi-threaded (-a) pinging (piped aligned streaming layout + upgraded summary)
out_mt="$("$IPING" -a -c 6 -i 0.04 "$pid1")"
echo "$out_mt" | grep -q "^\[seq=1 " || fail "missing grouped round header in -a streaming mode"
echo "$out_mt" | grep -q "TID .*NAME .*STATE .*LAST .*AVG .*MAX .*MDEV .*LOSS" || fail "missing aligned column header in -a streaming mode"
echo "$out_mt" | grep -q "SleeperThread" || fail "missing SleeperThread in -a mode"
echo "$out_mt" | grep -q "BusyWorker" || fail "missing BusyWorker in -a mode"
echo "$out_mt" | grep -q "SpawnerThread" || fail "missing SpawnerThread in -a mode"
echo "$out_mt" | grep -q "Per-thread summary (" || fail "missing per-thread summary table"
echo "$out_mt" | grep -q "MIN .*AVG .*MAX .*MDEV" || fail "missing MIN/AVG/MAX/MDEV columns in per-thread summary"
pass "Multi-threaded (-a) aligned streaming layout with named and ephemeral threads"

# 5b. Multi-threaded (-a) live TUI on PTY, NO_COLOR, height truncation, and --stream
if command -v python3 >/dev/null 2>&1; then
    python3 - "$IPING" "$pid1" <<'PY' || fail "PTY live TUI verification failed"
import fcntl, os, pty, re, select, struct, subprocess, sys, termios

iping_bin = sys.argv[1]
pid = sys.argv[2]

def run_pty(args, cols, rows, extra_env=None, remove_env=None):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    env = os.environ.copy()
    env["TERM"] = "xterm-256color"
    for k in (remove_env or []):
        env.pop(k, None)
    for k, v in (extra_env or {}).items():
        env[k] = v
    proc = subprocess.Popen([iping_bin] + args, stdin=slave, stdout=slave, stderr=slave, env=env)
    os.close(slave)
    chunks = []
    while True:
        r, _, _ = select.select([master], [], [], 1.0)
        if not r:
            if proc.poll() is not None:
                break
            continue
        try:
            data = os.read(master, 65536)
            if not data:
                break
            chunks.append(data)
        except OSError:
            break
    os.close(master)
    rc = proc.wait()
    return rc, b"".join(chunks).decode("utf-8", errors="replace")

# Live TUI at 110x20 with colors
rc, raw = run_pty(["-a", "-c", "4", "-i", "0.04", pid], 110, 20, remove_env=["NO_COLOR"])
assert rc == 0, f"expected rc=0, got {rc}"
assert "\x1b[?1049h" in raw and "\x1b[?1049l" in raw, "missing alt-screen enter/leave"
assert "\x1b[?25l" in raw and "\x1b[?25h" in raw, "missing cursor hide/show"
assert "HISTORY" in raw, "missing HISTORY sparkline column"
assert "SleeperThread" in raw and "BusyWorker" in raw, "missing named threads in TUI"
after_leave = raw.split("\x1b[?1049l")[-1]
assert "Per-thread summary (" in after_leave, "missing post-exit per-thread summary"

# Small height truncation + NO_COLOR=1
rc2, raw2 = run_pty(["-a", "-c", "3", "-i", "0.04", pid], 90, 10, extra_env={"NO_COLOR": "1"})
assert rc2 == 0, f"expected rc2=0, got {rc2}"
sgr_colors = re.findall(r"\x1b\[[1-9][0-9;]*m", raw2)
assert not sgr_colors, f"NO_COLOR emitted SGR codes: {sgr_colors}"
assert "more thread" in raw2, "expected height truncation notice at 10 rows"

# --stream (-S) disables live TUI even on a PTY (both -a and single-thread)
rc3, raw3 = run_pty(["-a", "-S", "-c", "2", "-i", "0.04", pid], 110, 20, remove_env=["NO_COLOR"])
assert rc3 == 0, f"expected rc3=0, got {rc3}"
assert "\x1b[?1049h" not in raw3, "--stream should not enter alt-screen"
assert "[seq=1 " in raw3, "--stream should emit grouped round headers"

# Single-thread live TUI on PTY
rc4, raw4 = run_pty(["-c", "4", "-i", "0.04", pid], 110, 14, remove_env=["NO_COLOR"])
assert rc4 == 0, f"expected rc4=0, got {rc4}"
assert "\x1b[?1049h" in raw4 and "\x1b[?1049l" in raw4, "single-thread missing alt-screen enter/leave"
assert "HISTORY" in raw4, "single-thread missing HISTORY sparkline column"
assert "single-thread" in raw4, "single-thread missing footer indicator"
after4 = raw4.split("\x1b[?1049l")[-1]
assert "iping statistics" in after4, "single-thread missing post-exit summary"

# Single-thread --stream (-S) on PTY
rc5, raw5 = run_pty(["-S", "-c", "2", "-i", "0.04", pid], 110, 14, remove_env=["NO_COLOR"])
assert rc5 == 0, f"expected rc5=0, got {rc5}"
assert "\x1b[?1049h" not in raw5, "single-thread --stream should not enter alt-screen"
assert "SEQ  TID" in raw5, "single-thread --stream missing aligned header"
PY
    pass "Live PTY TUI, sparkline, truncation, NO_COLOR, and --stream (single & multi-thread)"
fi

# 6. Ambiguous process-name resolution (2 dummy_target instances -> exit 2 + list)
pid2="$(start_target)"
set +e
err_ambig="$("$IPING" -c 1 dummy_target 2>&1 >/dev/null)"
rc=$?
set -e
[[ "$rc" -eq 2 ]] || fail "expected exit 2 for ambiguous name, got $rc"
echo "$err_ambig" | grep -q "$pid1" || fail "ambiguous error missing pid1"
echo "$err_ambig" | grep -q "$pid2" || fail "ambiguous error missing pid2"
stop_target "$pid2"
pass "Ambiguous process-name resolution exits 2 with PID list"

# 7. Target stopped with SIGSTOP (no crash, proper reporting, stays stopped!)
kill -STOP "$pid1"
sleep 0.05
st_before="$(read_proc_state "$pid1")"
[[ "$st_before" == "T" ]] || fail "expected target state T before ping, got $st_before"

out_stop="$("$IPING" -c 3 -i 0.04 "$pid1")"
echo "$out_stop" | grep -q "3 pings transmitted, 3 received" || fail "SIGSTOP target did not reply"
echo "$out_stop" | grep -q "STP:STOP" || fail "SIGSTOP target missing STP:STOP state label"

sleep 0.05
st_after="$(read_proc_state "$pid1")"
[[ "$st_after" == "T" ]] || fail "expected target to remain in state T after ping, got $st_after"
stop_target "$pid1"
pass "Target stopped with SIGSTOP handled cleanly and preserved in T state"

# 8. Target exiting mid-ping (single-PID and -a mode)
pid_short="$(start_target 0.25)"
out_exit="$("$IPING" -c 30 -i 0.04 "$pid_short" 2>&1)"
echo "$out_exit" | grep -q "exited" || fail "expected exit notice when target terminates mid-ping"
echo "$out_exit" | grep -q "iping statistics" || fail "missing stats after target exit"
wait "$pid_short" 2>/dev/null || true

pid_short_mt="$(start_target 0.25)"
out_exit_mt="$("$IPING" -a -c 30 -i 0.04 "$pid_short_mt" 2>&1)"
echo "$out_exit_mt" | grep -q "exited" || fail "expected exit notice in -a mode when target terminates"
echo "$out_exit_mt" | grep -q "Per-thread summary (" || fail "missing per-thread summary after target exit"
wait "$pid_short_mt" 2>/dev/null || true
pass "Target exiting mid-ping handled gracefully (single-PID and -a)"

# 9. Clean SIGINT shutdown (never leaves target stopped)
pid_int="$(start_target)"
sigint_log="$(mktemp)"
"$IPING" -i 0.04 "$pid_int" >"$sigint_log" 2>&1 &
iping_pid=$!
sleep 0.2
kill -INT "$iping_pid"
wait "$iping_pid" || fail "iping did not exit 0 after SIGINT"
grep -q "iping statistics" "$sigint_log" || fail "missing statistics after SIGINT"
rm -f "$sigint_log"

sleep 0.05
st_int="$(read_proc_state "$pid_int")"
if [[ "$st_int" == "T" || "$st_int" == "t" ]]; then
    fail "target was left stopped (state=$st_int) after SIGINT!"
fi
stop_target "$pid_int"
pass "Clean SIGINT shutdown prints stats and leaves target running"

printf '\nAll iping tests passed!\n'
