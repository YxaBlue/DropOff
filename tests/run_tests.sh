#!/usr/bin/env bash
# Localhost tests for DropOff (docs/test-plan.md section 3).
# Starts a receiver and senders on this machine, each with its own temporary HOME.
# Run through "make test" after "make".

source "$(dirname "$0")/harness.sh"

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
check "A5 second copy is saved as 'small (1).txt'" same_file "$WORK/small.txt" "$OUT/small (1).txt"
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
check "P1 sender reports the pairing" log_has "$WORK/pair.log" "Paired with rx"
check "P1 receiver is told who paired" wait_count "$RX_LOG" "Pairing request from pairer" 1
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
check "R1 Ctrl+C stops receive mode" log_has "$RX_LOG" "Stopped waiting"
check "R2 no partial files are left" test -z "$(ls "$OUT" | grep -v -e '\.txt$' -e '\.bin$')"

echo
echo "Receiving in the background"
start_receiver idle
OUT="$RX_HOME/DropOff"

# B1: receive while at the menu
cp "$WORK/second.bin" "$WORK/idle.bin"
send_answer 1 y "$WORK/idle.bin"
check "B1 file received while at the menu" same_file "$WORK/idle.bin" "$OUT/idle.bin"

# B2: send to its own listener, so it sends and receives at once
cp "$WORK/second.bin" "$WORK/self.bin"
printf '1\nm\n127.0.0.1\n%s\n' "$WORK/self.bin" >&7
answer 2 y
check "B2 send and receive at once: sender verified" wait_count "$RX_LOG" "verified by the receiver" 1
check "B2 send and receive at once: file received" same_file "$WORK/self.bin" "$OUT/self.bin"

# B5: a folder sends every file inside it, including subfolders
mkdir -p "$WORK/folder/sub"
head -c 3000 /dev/urandom > "$WORK/folder/f1.bin"
head -c 4000 /dev/urandom > "$WORK/folder/sub/f2.bin"
printf '1\nm\n127.0.0.1\n%s\n' "$WORK/folder" >&7
answer 3 y
answer 4 y
check "B5 folder: both files sent" wait_count "$RX_LOG" "Sent 2 of 2 files" 1
check "B5 folder: file in the folder" same_file "$WORK/folder/f1.bin" "$OUT/f1.bin"
check "B5 folder: file in a subfolder" same_file "$WORK/folder/sub/f2.bin" "$OUT/f2.bin"

# B6: a pattern sends the matching files; a declined one does not stop the rest
mkdir -p "$WORK/pattern"
printf 'a\n' > "$WORK/pattern/p1.txt"
printf 'b\n' > "$WORK/pattern/p2.txt"
printf 'c\n' > "$WORK/pattern/skip.bin"
printf '1\nm\n127.0.0.1\n%s\n' "$WORK/pattern/*.txt" >&7
answer 5 n
answer 6 y
check "B6 pattern: one sent, one declined" wait_count "$RX_LOG" "Sent 1 of 2 files" 1
check "B6 pattern: declined file not saved" no_file "$OUT/p1.txt"
check "B6 pattern: accepted file saved" same_file "$WORK/pattern/p2.txt" "$OUT/p2.txt"
check "B6 pattern: other files left out" no_file "$OUT/skip.bin"

# B3: discovery leaves this device out
echo 3 >&7
check "B3 discovery leaves this device out" wait_count "$RX_LOG" "No devices found" 1

# B4: Ctrl+C at an idle menu quits
kill -INT "$RX_PID"
for _ in $(seq 1 50); do kill -0 "$RX_PID" 2>/dev/null || break; sleep 0.1; done
check "B4 Ctrl+C at the menu quits" test ! -e "/proc/$RX_PID"
exec 7>&-
RX_PID=""

echo
echo "Command line"
"$BIN" --name 'bad name' < /dev/null > "$WORK/name.log" 2>&1
check "C1 invalid nickname is rejected" test "$?" -ne 0
"$BIN" --help > "$WORK/help.log" 2>&1
check "C2 --help prints usage" log_has "$WORK/help.log" "Usage:"
mkdir -p "$WORK/menu_home"
printf '9\nabc\n0\n' | HOME="$WORK/menu_home" "$BIN" > "$WORK/menu.log" 2>&1
check "C3 menu rejects 9 and text" test "$(grep -c 'Enter a number from 0 to 4' "$WORK/menu.log")" = 2

finish
