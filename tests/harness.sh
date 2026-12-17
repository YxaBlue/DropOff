# Shared helpers for the localhost test scripts. Source it from a script in tests/.
# Starts a DropOff receiver with its own temporary HOME and checks its output.

cd "$(dirname "${BASH_SOURCE[0]}")/.." || exit 1
BIN="$PWD/build/dropoff"
if [ ! -x "$BIN" ]; then
    echo "Build first: make" >&2
    exit 1
fi

WORK="$(mktemp -d)"
PASSED=0
FAILED=0
RX_PID=""

cleanup() {
    [ -n "$RX_PID" ] && kill -KILL "$RX_PID" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

pass() { echo "PASS  $1"; PASSED=$((PASSED + 1)); }
fail() { echo "FAIL  $1"; FAILED=$((FAILED + 1)); }

# check NAME COMMAND...  passes when the command succeeds
check() {
    local name="$1"
    shift
    if "$@"; then pass "$name"; else fail "$name"; fi
}

# wait_count FILE PATTERN COUNT  waits up to 10 s until PATTERN appears COUNT times in FILE
wait_count() {
    for _ in $(seq 1 100); do
        [ "$(grep -c -- "$2" "$1" 2>/dev/null)" -ge "$3" ] && return 0
        sleep 0.1
    done
    return 1
}

# start_receiver [idle]  starts DropOff in the background with its own HOME and opens
# receive mode (menu 2); with "idle" it stays at the menu and receives in the background
start_receiver() {
    RX_HOME="$WORK/rx_home"
    RX_LOG="$WORK/rx.log"
    RX_IN="$WORK/rx.in"
    rm -rf "$RX_HOME" "$RX_IN" "$RX_LOG"
    mkdir -p "$RX_HOME"
    mkfifo "$RX_IN"
    HOME="$RX_HOME" "$BIN" --name rx < "$RX_IN" > "$RX_LOG" 2>&1 &
    RX_PID=$!
    exec 7> "$RX_IN"
    if [ "$1" = idle ]; then
        wait_count "$RX_LOG" "Receiving files in the background" 1
    else
        echo 2 >&7
        wait_count "$RX_LOG" "Listening on port" 1
    fi
}

# answer N TEXT  types TEXT at the receiver once it shows its Nth prompt
answer() {
    wait_count "$RX_LOG" "Accept this file" "$1" && echo "$2" >&7
}

# stop_receiver  presses Ctrl+C in the receiver, then exits its menu
stop_receiver() {
    kill -INT "$RX_PID" 2>/dev/null
    wait_count "$RX_LOG" "Stopped waiting" 1
    echo 0 >&7
    exec 7>&-
    wait "$RX_PID" 2>/dev/null
    RX_PID=""
}

same_file() { cmp -s "$1" "$2"; }
no_file() { [ ! -e "$1" ]; }
log_has() { grep -q -- "$2" "$1"; }

# finish  prints the totals; the script's exit status is 0 only if nothing failed
finish() {
    echo
    echo "$PASSED passed, $FAILED failed"
    [ "$FAILED" -eq 0 ]
}
