#!/usr/bin/env bash
# Receiver failure tests for DropOff (T28, T29; docs/test-plan.md M10, M12, M13, M15).
# Starts a real receiver on this machine, then uses build/fake_sender to break the protocol
# on purpose: disk full, hash mismatch, connection loss, a stalled sender, a sender cancel,
# invalid messages and unsafe filenames. Takes about 20 s because of the 15 s I/O timeout.
# Run through "make test".

source "$(dirname "$0")/harness.sh"

FAKE="$PWD/build/fake_sender"
if [ ! -x "$FAKE" ]; then
    echo "Build first: make build/fake_sender" >&2
    exit 1
fi
PROMPTS=0

# fake ARGS...  runs the fake sender; its replies go to $WORK/fake.log
fake() {
    "$FAKE" "$@" > "$WORK/fake.log" 2>&1
}

# fake_accepted ARGS...  runs the fake sender and accepts its offer at the receiver's prompt
fake_accepted() {
    PROMPTS=$((PROMPTS + 1))
    answer "$PROMPTS" y &
    local helper=$!
    fake "$@"
    wait "$helper"
}

# Wait for the receiver thread to finish deleting a file after the sender is done
gone() {
    for _ in $(seq 1 50); do
        [ ! -e "$1" ] && return 0
        sleep 0.1
    done
    return 1
}

start_receiver
OUT="$RX_HOME/DropOff"
printf 'path test\n' > "$WORK/path.txt"
head -c 40000 /dev/urandom > "$WORK/corrupt.bin"
printf 'still alive\n' > "$WORK/after.txt"

echo "Refused before the prompt"
fake offer huge.bin 1152921504606846976
check "F1 disk full: ERROR DISK_FULL" log_has "$WORK/fake.log" "reply ERROR 2"
check "F1 disk full: the user is not asked" test "$(grep -c "Accept this file" "$RX_LOG")" = 0
check "F1 disk full: no file" no_file "$OUT/huge.bin"

fake early-chunk
check "F2 message before OFFER: ERROR BAD_REQUEST" log_has "$WORK/fake.log" "reply ERROR 3"

fake offer .. 10
check "F3 name '..': ERROR BAD_REQUEST" log_has "$WORK/fake.log" "reply ERROR 3"

echo
echo "Failures after ACCEPT"
fake_accepted send ../../escape.txt "$WORK/path.txt"
check "F4 unsafe name: SUCCESS" log_has "$WORK/fake.log" "reply SUCCESS"
check "F4 unsafe name: saved as escape.txt in ~/DropOff" same_file "$WORK/path.txt" "$OUT/escape.txt"
check "F4 unsafe name: nothing written outside ~/DropOff" no_file "$WORK/escape.txt"

fake_accepted bad-hash corrupt.bin "$WORK/corrupt.bin"
check "F5 hash mismatch: ERROR HASH_MISMATCH" log_has "$WORK/fake.log" "reply ERROR 1"
check "F5 hash mismatch: the receiver reports it" log_has "$RX_LOG" "SHA-256 checksum mismatch"
check "F5 hash mismatch: file deleted" gone "$OUT/corrupt.bin"

fake_accepted long-chunk toolong.bin
check "F6 oversized chunk: ERROR BAD_REQUEST" log_has "$WORK/fake.log" "reply ERROR 3"
check "F6 oversized chunk: file deleted" gone "$OUT/toolong.bin"

fake_accepted cancel cancelled.bin
check "F7 sender cancel: the receiver reports it" wait_count "$RX_LOG" "The sender cancelled" 1
check "F7 sender cancel: partial file deleted" gone "$OUT/cancelled.bin"

fake_accepted drop dropped.bin
check "F8 connection lost: the receiver reports it" wait_count "$RX_LOG" "Transfer failed" 1
check "F8 connection lost: partial file deleted" gone "$OUT/dropped.bin"

echo "      waiting for the receiver's 15 s I/O timeout..."
fake_accepted stall stalled.bin
check "F9 stalled sender: the receiver times out" log_has "$RX_LOG" "Transfer failed: timed out"
check "F9 stalled sender: partial file deleted" gone "$OUT/stalled.bin"

echo
echo "Receiver after the failures"
fake_accepted send after.txt "$WORK/after.txt"
check "F10 a normal transfer still succeeds" same_file "$WORK/after.txt" "$OUT/after.txt"
check "F10 no partial files are left" test "$(ls "$OUT" | tr '\n' ' ')" = "after.txt escape.txt "

stop_receiver
# With "make asan" the receiver prints memory errors and leaks to its log
check "F11 no sanitizer reports" test "$(grep -c "Sanitizer" "$RX_LOG")" = 0

finish
