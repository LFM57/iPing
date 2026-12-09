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

# 2. Single-PID pinging + statistics output
pid1="$(start_target)"
out="$("$IPING" -c 5 -i 0.05 "$pid1")"
echo "$out" | grep -q "^IPING dummy_target (pid=$pid1)" || fail "missing header in single-PID mode"
echo "$out" | grep -q "reply from pid=$pid1 (dummy_target) iping_seq=5 time=" || fail "missing seq=5 reply"
echo "$out" | grep -q "5 pings transmitted, 5 received, 0.0% packet loss" || fail "missing summary counts"
echo "$out" | grep -q "rtt min/avg/max/mdev =" || fail "missing RTT summary"
pass "Single-PID pinging and statistics output"

# 3. Quiet mode (-q)
out_q="$("$IPING" -q -c 3 -i 0.03 "$pid1")"
echo "$out_q" | grep -q "^IPING dummy_target (pid=$pid1)" || fail "missing header in quiet mode"
echo "$out_q" | grep -q "3 pings transmitted, 3 received" || fail "missing summary in quiet mode"
if echo "$out_q" | grep -q "^reply from "; then
    fail "quiet mode printed per-reply lines"
fi
pass "Quiet mode (-q)"

# 4. Process-name resolution (unique match)
out_name="$("$IPING" -c 3 -i 0.03 dummy_target)"
echo "$out_name" | grep -q "reply from pid=$pid1 (dummy_target) iping_seq=3 time=" || fail "process-name resolution failed"
pass "Process-name resolution (single match)"

# 5. Multi-threaded (-a) pinging showing all named threads + dynamic threads
out_mt="$("$IPING" -a -c 6 -i 0.04 "$pid1")"
echo "$out_mt" | grep -q "reply from pid=$pid1 tid=" || fail "missing tid= in -a mode"
echo "$out_mt" | grep -q "(SleeperThread)" || fail "missing SleeperThread in -a mode"
echo "$out_mt" | grep -q "(BusyWorker)" || fail "missing BusyWorker in -a mode"
echo "$out_mt" | grep -q "(SpawnerThread)" || fail "missing SpawnerThread in -a mode"
echo "$out_mt" | grep -q "Per-thread summary:" || fail "missing per-thread summary table"
pass "Multi-threaded (-a) pinging with named and ephemeral threads"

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
echo "$out_stop" | grep -q "\[stopped: SIGSTOP\]" || fail "SIGSTOP target missing [stopped: SIGSTOP] annotation"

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
echo "$out_exit_mt" | grep -q "Per-thread summary:" || fail "missing per-thread summary after target exit"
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
