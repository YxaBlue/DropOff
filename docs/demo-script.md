# DropOff demo script (T32)

About 10 minutes on two Linux laptops, **A** (sender, `--name alice`) and **B** (receiver, `--name bob`). A third laptop **C** is optional, for step 8. Each step says what to type, what the audience should see, and who explains it.

Suggested speakers by module: discovery (M1), sending (M2), receiving (M3), integrity and pairing (M4), Wireshark and testing (M5).

## Before the demo (15 minutes, not on stage)

Do this on **every** laptop:

```bash
git pull && make                       # builds build/dropoff
make test                              # expect "48 passed" and "22 passed"
mv ~/DropOff ~/DropOff-before-demo 2>/dev/null   # start with an empty download folder
rm -f ~/.dropoff/peers.conf            # forget old pairings (keeps the device ID)
sudo ufw allow 45454/udp && sudo ufw allow 45455/tcp   # only if ufw is active
```

On **A**, create the demo files:

```bash
mkdir -p ~/demo/album/trip
seq 1 5000 > ~/demo/notes.txt
head -c 300M /dev/urandom > ~/demo/big.bin
for n in 1 2 3; do seq $n 9000 > ~/demo/album/photo$n.txt; done
seq 1 100 > ~/demo/album/trip/day1.txt
sha256sum ~/demo/notes.txt             # write down the first 8 characters
```

Connect every laptop to the **same network**. A phone hotspot is the safest choice: campus Wi-Fi often blocks traffic between devices. Write down B's IP (`ip -4 addr`) in case discovery fails.

Rehearse steps 1 and 2 once. If B shows up in A's list, the network and firewall are fine.

## 1. Start (both, 30 s) — M3

```bash
./build/dropoff --name bob      # on B
./build/dropoff --name alice    # on A
```

**Expect:** both print `Receiving files in the background as "…" on port 45455`, then the menu.
**Say:** every device listens from the moment it starts: a pthread accepts TCP on 45455, and another answers discovery on UDP 45454. So you can receive while using the menu.

## 2. Discover and pair (1 min) — M1, M4

On A: `3` (Discover devices).

**Expect:** `(1) bob [xxxxxxxx]  <B's IP>:45455` within about 2 seconds.
**Say:** A broadcasts a 5-byte `DISCOVER`; every DropOff answers with a unicast `ANNOUNCE` (nickname, device ID, TCP port). A uses the reply's source address as B's IP, and lists devices by device ID, so two devices with the same name both show up.

On A: `1` (pair with bob).

**Expect:** A prints `Paired with bob.`; B prints `Pairing request from alice (<A's IP>)`.
**Say:** the pairing is saved in `~/.dropoff/peers.conf`. Next time A connects straight to B, and if B's IP changed, A rediscovers it by device ID.

## 3. Send a file (1 min) — M2, M3, M4

On A: `1`, then `1` (bob), then `~/demo/notes.txt`.
On B: answer `y`.

**Expect:** progress on both sides, then `File sent and verified by the receiver using SHA-256` on A and `SHA-256 verified. File saved to ~/DropOff/notes.txt` on B.
**Show:** run `sha256sum ~/DropOff/notes.txt` on B; it matches what you wrote down.
**Say:** `OFFER` (name and size), `ACCEPT`, then 16 KiB `CHUNK`s. `FINISH` carries the sender's SHA-256, and the receiver hashes what it saved before answering `SUCCESS`.

## 4. A big file, then cancel it (1 min) — M2, M3

On A: `1`, `1`, `~/demo/big.bin`. On B: `y`.

**Expect:** speed and time left on both sides (for example `45.0 MiB/s, 0:05 left`).
Press **Ctrl+C on A** at about 30%.

**Expect:** A stops; B prints `The sender cancelled the transfer`. Run `ls ~/DropOff` on B: no `big.bin`, because the partial file is deleted.
**Say:** either side can cancel. It sends `CANCEL` and waits briefly before closing, so the message isn't lost.

## 5. Decline, and the same name twice (1 min) — M3

On A: send `~/demo/notes.txt` again. On B: answer `n`.
**Expect:** A prints `The receiver declined the file`. Nothing is saved.

Send `~/demo/notes.txt` once more. On B: `y`.
**Expect:** saved as `~/DropOff/notes (1).txt`. DropOff never overwrites a file.

## 6. Send a folder (1 min) — M2

On A: `1`, `1`, `~/demo/album`. On B: `y` for each file.
**Expect:** `(1 of 4)` … `(4 of 4)`, then `Sent 4 of 4 files.`
**Say:** a folder or a pattern such as `~/pics/*.jpg` is sent as one transfer per file. A declined file doesn't stop the rest.

## 7. Manual IP (30 s) — M4

On A: `1`, then `m`, then `<B's IP>`, then `~/demo/notes.txt`. On B: `y`.
**Say:** if a network blocks broadcast, you can still send by typing the address.

## 8. Two senders at once (optional, needs C, 1 min) — M3

A and C both send a file to B at the same time.
**Expect:** B asks about one offer, then the other; both transfers verify.
**Say:** one thread per connection; the prompt is shared, so questions come one at a time.

## 9. Wireshark (2 min) — M5

Open a capture recorded on a real LAN, with the DropOff dissector loaded:

```bash
wireshark -X lua_script:tools/wireshark/dropoff.lua docs/captures/transfer.pcapng
```

**Show:** frame 4 `OFFER transfer.txt (38893 bytes)`, frame 6 `ACCEPT`, the `CHUNK`s, frame 19 `CHUNK 6125 bytes, FINISH`, and frame 21 `SUCCESS`. Click the OFFER and point at the bytes: type `01`, the 4-byte transfer ID, `transfer.txt\n`, `38893\n`. `docs/captures/README.md` has the notes for every capture, including `discovery.pcapng` and `cancel.pcapng`.

## 10. Exit — M3

`0` on both. **Say:** exiting waits for incoming transfers that are still running.

## If something goes wrong

| Problem | Fix on stage |
|---|---|
| `No devices found` | Use step 7 (manual IP) and move on. Later: check the firewall, or switch to a phone hotspot. |
| `Port 45455 is in use` | Another DropOff is running: `pkill dropoff`, then start again. |
| Connection refused or times out by IP | B isn't running DropOff, B's firewall blocks TCP 45455, or the IP is wrong (`ip -4 addr` on B). |
| No network at all | Run both on one laptop: start `bob` in one terminal, `alice` in another (it warns the port is in use but can send), then send with `m` and `127.0.0.1`. |
| Wireshark GUI not installed | `tshark -r docs/captures/transfer.pcapng -X lua_script:tools/wireshark/dropoff.lua` shows the same lines. |
