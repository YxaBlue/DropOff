#!/usr/bin/env bash
# Localhost tests for DropOff (docs/test-plan.md section 3).
# Starts a receiver and senders on this machine, each with its own temporary HOME.
# Run through "make test" after "make".

cd "$(dirname "$0")/.." || exit 1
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

# start_receiver  starts the receive mode in the background with its own HOME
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
    echo 2 >&7
    wait_count "$RX_LOG" "Listening on port" 1
}

# answer N TEXT  types TEXT at the receiver once it shows its Nth prompt
answer() {
    wait_count "$RX_LOG" "Accept this file" "$1" && echo "$2" >&7
}

# stop_receiver  presses Ctrl+C in the receiver, then exits its menu
stop_receiver() {
    kill -INT "$RX_PID" 2>/dev/null
    wait_count "$RX_LOG" "Stopped receiving" 1
    echo 0 >&7
    exec 7>&-
    wait "$RX_PID" 2>/dev/null
    RX_PID=""
}

# send FILE [NAME]  sends to 127.0.0.1 by typing the address; output goes to $WORK/tx.log
send() {
    local home="$WORK/tx_home_${2:-tx}"
    mkdir -p "$home"
    printf '1\nm\n127.0.0.1\n%s\n0\n' "$1" | HOME="$home" "$BIN" --name "${2:-tx}" > "$WORK/tx.log" 2>&1
}

# send_answer N TEXT FILE  sends FILE and types TEXT at the receiver's Nth prompt
send_answer() {
    answer "$1" "$2" &
    local helper=$!
    send "$3"
    wait "$helper"
}

same_file() { cmp -s "$1" "$2"; }
no_file() { [ ! -e "$1" ]; }
log_has() { grep -q -- "$2" "$1"; }

echo "Test files"
printf 'hello from DropOff\n' > "$WORK/small.txt"
: > "$WORK/empty.bin"
head -c 5242880 /dev/urandom > "$WORK/big.bin"
head -c 40000 /dev/urandom > "$WORK/second.bin"

echo
echo "Transfers"
start_receiver
OUT="$RX_HOME/DropOff"

send_answer 1 y "$WORK/small.txt"
check "A1 small file is identical" same_file "$WORK/small.txt" "$OUT/small.txt"
check "A1 sender reports verified" log_has "$WORK/tx.log" "verified by the receiver"

send_answer 2 y "$WORK/empty.bin"
check "A2 empty file is saved" same_file "$WORK/empty.bin" "$OUT/empty.bin"

send_answer 3 y "$WORK/big.bin"
check "A3 5 MiB file is identical" same_file "$WORK/big.bin" "$OUT/big.bin"
check "A3 sender shows progress" log_has "$WORK/tx.log" "Sending: 5242880 of 5242880 bytes (100%)"
check "A3 receiver shows progress" log_has "$RX_LOG" "Receiving: 5242880 of 5242880 bytes (100%)"

cp "$WORK/second.bin" "$WORK/declined.bin"
send_answer 4 n "$WORK/declined.bin"
check "A4 declined file is not saved" no_file "$OUT/declined.bin"
check "A4 sender reports decline" log_has "$WORK/tx.log" "declined"

send_answer 5 y "$WORK/small.txt"
check "A5 second copy with the same name fails" log_has "$WORK/tx.log" "receiver reported an error"
check "A5 first copy is untouched" same_file "$WORK/small.txt" "$OUT/small.txt"

# A7: a 255-character name is the longest the protocol allows
LONG="$(printf 'a%.0s' $(seq 1 251)).txt"
cp "$WORK/small.txt" "$WORK/$LONG"
send_answer 6 y "$WORK/$LONG"
check "A7 255-character filename is saved" same_file "$WORK/small.txt" "$OUT/$LONG"

# A8: a name with non-ASCII characters is refused by the sender before connecting
cp "$WORK/small.txt" "$WORK/résumé.txt"
send "$WORK/résumé.txt"
check "A8 non-ASCII filename is refused" log_has "$WORK/tx.log" "plain ASCII"
check "A8 nothing was sent" no_file "$OUT/résumé.txt"

# Two senders at once: both offers appear, answered one at a time (threads)
cp "$WORK/second.bin" "$WORK/c1.bin"
head -c 70000 /dev/urandom > "$WORK/c2.bin"
send "$WORK/c1.bin" tx1 &
SEND1=$!
send "$WORK/c2.bin" tx2 &
SEND2=$!
answer 7 y
answer 8 y
wait "$SEND1" "$SEND2"
check "M14 concurrent transfer 1 is identical" same_file "$WORK/c1.bin" "$OUT/c1.bin"
check "M14 concurrent transfer 2 is identical" same_file "$WORK/c2.bin" "$OUT/c2.bin"

echo
echo "Discovery and pairing"
TXH="$WORK/tx_home_pair"
mkdir -p "$TXH"
printf '3\n\n0\n' | HOME="$TXH" "$BIN" --name pairer > "$WORK/disc.log" 2>&1
check "A6 discovery lists the receiver" log_has "$WORK/disc.log" "(1) rx \["
check "A6 receiver is listed once" test "$(grep -c '(1) rx' "$WORK/disc.log")" = 1

printf '3\n1\n0\n' | HOME="$TXH" "$BIN" --name pairer > "$WORK/pair.log" 2>&1
check "M3 pairing saves peers.conf" log_has "$TXH/.dropoff/peers.conf" "^rx|"
printf '4\n\n0\n' | HOME="$TXH" "$BIN" --name pairer > "$WORK/list.log" 2>&1
check "M3 pairing survives a restart" log_has "$WORK/list.log" "(1) rx \["

cp "$WORK/second.bin" "$WORK/paired.bin"
answer 9 y &
HELPER=$!
printf '1\n1\n%s\n0\n' "$WORK/paired.bin" | HOME="$TXH" "$BIN" --name pairer > "$WORK/tx.log" 2>&1
wait "$HELPER"
check "M5 send to a paired device" same_file "$WORK/paired.bin" "$OUT/paired.bin"

# Break the stored port so the connection fails, then expect rediscovery to repair it
sed -i 's/|45455$/|45999/' "$TXH/.dropoff/peers.conf"
cp "$WORK/second.bin" "$WORK/again.bin"
answer 10 y &
HELPER=$!
printf '1\n1\n%s\n0\n' "$WORK/again.bin" | HOME="$TXH" "$BIN" --name pairer > "$WORK/tx.log" 2>&1
wait "$HELPER"
check "M6 rediscovery finds the device again" log_has "$WORK/tx.log" "Found rx at"
check "M6 transfer succeeds after rediscovery" same_file "$WORK/again.bin" "$OUT/again.bin"
check "M6 address book is repaired" log_has "$TXH/.dropoff/peers.conf" "|45455$"

printf '4\nr\n1\n\n0\n' | HOME="$TXH" "$BIN" --name pairer > "$WORK/remove.log" 2>&1
check "M4 removed pairing is gone" test ! -s "$TXH/.dropoff/peers.conf"

echo
echo "Cancel (Ctrl+C)"
# R3: the receiver cancels while its user is being asked; the receiver keeps running
cp "$WORK/second.bin" "$WORK/cancel1.bin"
mkdir -p "$WORK/tx_home_c1"
(printf '1\nm\n127.0.0.1\n%s\n' "$WORK/cancel1.bin"; sleep 6; echo 0) | HOME="$WORK/tx_home_c1" "$BIN" --name c1 > "$WORK/c1.log" 2>&1 &
wait_count "$RX_LOG" "Accept this file" 11
kill -INT "$RX_PID"
wait_count "$WORK/c1.log" "receiver cancelled the transfer" 1
check "R3 sender learns the receiver cancelled" log_has "$WORK/c1.log" "receiver cancelled the transfer"
check "R3 nothing was saved" no_file "$OUT/cancel1.bin"
check "R3 receiver keeps running" kill -0 "$RX_PID"

# R4: the sender cancels while waiting for the decision
cp "$WORK/second.bin" "$WORK/cancel2.bin"
mkdir -p "$WORK/tx_home_c2"
(printf '1\nm\n127.0.0.1\n%s\n' "$WORK/cancel2.bin"; sleep 6; echo 0) | HOME="$WORK/tx_home_c2" "$BIN" --name c2 > "$WORK/c2.log" 2>&1 &
SENDER_PID=$!
wait_count "$WORK/c2.log" "Waiting for the receiver" 1
kill -INT "$SENDER_PID"
wait_count "$WORK/c2.log" "Transfer cancelled" 1
check "R4 sender reports the cancel" log_has "$WORK/c2.log" "Transfer cancelled"
wait_count "$RX_LOG" "Accept this file" 12
echo n >&7
sleep 1
check "R4 nothing was saved" no_file "$OUT/cancel2.bin"

stop_receiver

echo
echo "Receiver stops and refuses"
check "R1 Ctrl+C stops receive mode" log_has "$RX_LOG" "Stopped receiving"
check "R2 no partial files are left" test -z "$(ls "$OUT" | grep -v -e '\.txt$' -e '\.bin$')"

echo
echo "Command line"
"$BIN" --name 'bad name' < /dev/null > "$WORK/name.log" 2>&1
check "C1 invalid nickname is rejected" test "$?" -ne 0
"$BIN" --help > "$WORK/help.log" 2>&1
check "C2 --help prints usage" log_has "$WORK/help.log" "Usage:"
mkdir -p "$WORK/menu_home"
printf '9\nabc\n0\n' | HOME="$WORK/menu_home" "$BIN" > "$WORK/menu.log" 2>&1
check "C3 menu rejects 9 and text" test "$(grep -c 'Enter a number from 0 to 4' "$WORK/menu.log")" = 2

echo
echo "$PASSED passed, $FAILED failed"
[ "$FAILED" -eq 0 ]
