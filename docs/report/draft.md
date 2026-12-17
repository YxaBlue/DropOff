# DropOff: peer-to-peer file transfer on a local network

Draft for the final report (T31), kept in `docs/report/`. Fill in the parts marked **[TODO]**. Every number below comes from the test runs recorded in `docs/test-plan.md` and the captures in `docs/captures/`.

**[TODO]** Course, section, instructor, team members and roles, submission date.

## 1. Overview

DropOff sends files between Linux computers on the same local network, in the spirit of AirDrop and LocalSend. It is written in C11 with POSIX sockets and pthreads, and uses no networking libraries above the socket API. OpenSSL is used only to compute SHA-256.

A user starts DropOff on each computer. Devices find each other automatically with a UDP broadcast, can be paired (saved in an address book), and send files over TCP. The receiver is asked to accept or decline each file. Every file is checked with SHA-256 before it is kept.

Features delivered:

| Feature | How |
|---|---|
| Discovery | UDP broadcast `DISCOVER` on port 45454, unicast `ANNOUNCE` replies |
| Pairing and rediscovery | Address book in `~/.dropoff/peers.conf`; a paired device whose IP changed is found again by device ID |
| Transfer | TCP on port 45455, `OFFER` / `ACCEPT` or `DECLINE`, 16 KiB `CHUNK`s |
| Integrity | Sender's SHA-256 in `FINISH`; receiver re-hashes and answers `SUCCESS` or `ERROR` |
| Receive while doing anything else | Background listener, one thread per connection |
| Progress | Bytes, percent, speed and time left, on both sides |
| Cancel and timeouts | `CANCEL` from either side; timeouts on every network step |
| Safety | Filenames stripped of paths, free disk space checked, no file ever overwritten |
| Manual fallback | Send to a typed IP address when broadcast is blocked |
| Several files | A folder or a pattern such as `~/pics/*.jpg`, one transfer per file |
| Wireshark | A Lua dissector that decodes every DropOff message |

Not done: TLS encryption (the instructor marked it optional) and resuming an interrupted transfer.

## 2. Design

### Modules

About 3,500 lines of C in twelve modules, one header and one source file each:

| Module | Responsibility |
|---|---|
| `main.c`, `cli.c` | Options, menu, choosing a target (paired, discovered or typed IP), pairing |
| `discovery.c` | Broadcast `DISCOVER`, collect `ANNOUNCE` for 2 s, background responder, rediscovery |
| `sender.c`, `receiver.c` | The two ends of a transfer |
| `proto.c`, `net.c` | Packing and parsing messages; send-all and receive-all loops, timeouts |
| `hash.c` | SHA-256 through the OpenSSL EVP API |
| `peers.c` | Device identity and address book |
| `files.c` | Expanding a folder or pattern into a list of files |
| `input.c` | The only reader of the keyboard (see section 4) |
| `util.c` | Filenames, free disk space, progress display, Ctrl+C handling |

### Threads

| Thread | Job |
|---|---|
| Main | Menu and sending |
| Accept thread | Accepts TCP connections on 45455 and starts a thread for each |
| One per connection | Runs one incoming transfer or pairing notification |
| Discovery responder | Answers `DISCOVER` on UDP 45454 |
| Keyboard reader | Reads stdin and hands each line to whoever is waiting for it |

Because every device listens from startup, a device can receive while its user is sending, and two senders can send to one receiver at the same time.

Every device runs both halves at once. The diagram shows A sending to B:

```mermaid
flowchart LR
    subgraph A["Device A (sending)"]
        menu["Main thread: menu (cli.c)"] --> sender["sender.c"]
        menu --> search["discovery.c: search"]
        sender --> wireA["proto.c and net.c"]
    end
    subgraph B["Device B (receiving)"]
        acceptT["Accept thread: TCP 45455"] --> connT["Connection thread (receiver.c)"]
        keys["Keyboard thread (input.c)"] -- "y / n answer" --> connT
        responder["Responder thread: UDP 45454"]
        connT --> disk["~/DropOff/ and SHA-256 (hash.c)"]
    end
    search -- "DISCOVER (broadcast)" --> responder
    responder -- "ANNOUNCE (unicast)" --> search
    wireA -- "OFFER, CHUNK, FINISH" --> connT
    connT -- "ACCEPT or DECLINE, SUCCESS or ERROR" --> wireA
```

## 3. Protocol

The full specification is `docs/protocol.md`. Summary:

- Every message starts with a 1-byte type. Integers are unsigned and big-endian, packed field by field; structs are never sent as-is. Text fields end with `\n`.
- One TCP connection carries one transfer (or one pairing notification).

| Type | Message | Transport | Sent by | Content after the type byte |
|---|---|---|---|---|
| 1 | `OFFER` | TCP | Sender | transfer ID (4), filename `\n`, size in decimal `\n` |
| 2 | `ACCEPT` | TCP | Receiver | — |
| 3 | `DECLINE` | TCP | Receiver | — |
| 4 | `SUCCESS` | TCP | Receiver | — |
| 5 | `ERROR` | TCP | Receiver | reason (1): hash mismatch, disk full, bad request, internal |
| 6 | `DISCOVER` | UDP | Searcher | discovery ID (4) |
| 7 | `ANNOUNCE` | UDP | Every device | discovery ID (4), device ID (16), TCP port (2), nickname length (1), nickname |
| 8 | `FINISH` | TCP | Sender | SHA-256 (32) |
| 9 | `CANCEL` | TCP | Either side | transfer ID (4) |
| 10 | `CHUNK` | TCP | Sender | length (4, 1–16384), data |
| 11 | `PAIR` | TCP | Pairing device | nickname `\n` |

A transfer: connect, `OFFER`, the receiver is prompted (60 s), `ACCEPT`, `CHUNK`s until the declared size, `FINISH`, and the receiver answers `SUCCESS` or `ERROR`.

Design choices worth explaining:

- **ANNOUNCE carries no IP address.** A computer with several interfaces can't know which address the other side can reach, so the searcher uses the reply's source address.
- **The sender hashes before connecting,** so the receiver never waits on an open connection while a large file is hashed.
- **Explicit chunk lengths** let the receiver reject a bad stream immediately (a length of 0, over 16 KiB, or beyond the declared size).
- **Timeouts on every step:** connect 5 s, prompt 60 s, any read or write 15 s, the final result 90 s (the receiver may be hashing a large file).

## 4. Implementation highlights

- **Partial reads and writes:** TCP may deliver a message in pieces or several messages at once. `net_send_all` and `net_recv_all` loop until the exact number of bytes has moved, and every message is parsed from a known length.
- **One keyboard reader:** the menu and the background receiver both need user input ("Accept this file?"). A single thread reads stdin; a pending question takes priority over the menu, and text typed before a question appears is discarded, so a stray keypress can't accept a file.
- **Ctrl+C:** cancels every running transfer on that device; with nothing running, it quits. An atomic counter, set only in the signal handler, is checked by every transfer loop.
- **Never losing the last message:** when a device sends `CANCEL` or `ERROR` while the other side is still sending, closing at once makes the kernel answer with a TCP reset that can destroy the message before it is read. DropOff half-closes, discards incoming data for up to 2 s, then closes.
- **Safe files:** incoming names lose any path part; `.`, `..` and empty names are refused. The file is created with `O_EXCL`, so an existing file is never overwritten: the copy becomes `name (1).ext`. Free space is checked before the prompt. A cancelled, failed or unverified file is deleted.

## 5. Testing

### Automated (run with `make test`)

| Suite | Checks | What it covers |
|---|---|---|
| `tests/run_tests.sh` | 46 | Transfers of empty, small and multi-chunk files; decline; duplicate names; discovery; pairing; rediscovery; folder and pattern sends; receiving at the menu; Ctrl+C |
| `tests/failure_tests.sh` | 22 | A deliberately misbehaving sender (`tests/fake_sender.c`): early chunks, wrong hash, oversized chunk, cancel, dropped connection, stalled sender |

Both suites pass on Arch Linux and on Debian 13; on Arch they also pass under AddressSanitizer with no reports. ThreadSanitizer found one race (on the Ctrl+C counter), which is fixed. Valgrind reports no leaks on either side; the only note is the keyboard thread's stack, listed as "possibly lost" because that thread is still waiting for input at exit.

### Two machines

Run between an Arch Linux laptop and a Debian 13 machine on the same home Wi-Fi, and over Tailscale between two Arch machines:

| Test | Result |
|---|---|
| Broadcast reaches the other device | Pass (through both `255.255.255.255` and the subnet broadcast) |
| Discovery in both directions | Pass |
| Duplicate nicknames listed separately | Pass |
| Pairing | Pass |
| Send, decline, same name twice | Pass |
| Cancel by the sender and by the receiver; partial file deleted | Pass |
| Folder send | Pass |
| Arch ↔ Debian in both directions | Pass, SHA-256 identical |

### Speed

| Path | Speed |
|---|---|
| Same machine (localhost), 1 GiB | about 310 MiB/s |
| Tailscale between two machines, 100 MiB | about 45 MiB/s |
| Home Wi-Fi, 5 MiB | about 22.5 MiB/s |

**[TODO]** Add screenshots of a transfer on both screens.

## 6. Wireshark analysis

`tools/wireshark/dropoff.lua` teaches Wireshark the DropOff protocol. The captures in `docs/captures/` were recorded on the home Wi-Fi; `docs/captures/README.md` explains each frame. Key observations:

- **Discovery:** each search sends `DISCOVER` to `255.255.255.255` and to `192.168.1.255`, twice. Every device answers every copy, so the searcher removes duplicates by device ID.
- **Transfer:** `OFFER transfer.txt (38893 bytes)`, `ACCEPT`, two `CHUNK 16384 bytes`, then `CHUNK 6125 bytes, FINISH` in one frame, then `SUCCESS`. The SHA-256 in `FINISH` matches `sha256sum` of the original file.
- **TCP and messages don't line up:** one message can span several TCP segments, and one segment can carry several messages. This is why the receiver must parse by length and can't assume one `recv()` is one message.
- **Cancel:** the receiver's `CANCEL` carries the same transfer ID as the `OFFER`.

**[TODO]** Add annotated screenshots of `transfer.pcapng` (frames 4 and 19) and `discovery.pcapng` (frames 1 and 3).

## 7. Challenges and lessons

- **Lost error messages.** A test sender kept streaming after the receiver rejected the file. The receiver's `ERROR` was destroyed by a TCP reset before the sender read it. Fixed by half-closing and draining before closing.
- **Firewalls break discovery quietly.** On a machine with ufw (default deny), `DISCOVER` went out but the `ANNOUNCE` replies were dropped: a reply to a broadcast doesn't match the firewall's connection tracking. Opening UDP 45454 and TCP 45455 fixed it, and the README now says so.
- **Virtual machines and NAT.** WSL2 sits behind NAT, so its broadcasts never reach the real network. Discovery tests need two physical machines (or a bridged network).
- **Two prompts, one keyboard.** Once receiving ran in the background, a file prompt could appear while the menu was waiting for input. A single keyboard-reader thread with priorities solved it.
- **Tests that lie.** A Wireshark capture with a snapshot length limit made the dissector "see" messages that were never sent, because cut-off packets were parsed as data. The dissector now skips cut-off packets and only accepts the messages each side can send.
- **Merges that compile but break.** Two branches merged without a conflict but together made the dissector reject the new `PAIR` message. A real capture caught it.

**[TODO]** Add team-process lessons (task split, reviews, deadlines).

## 8. Limitations and future work

- No encryption or authentication. Anyone on the network can offer a file (the receiver must still accept it) or send a pairing notification. TLS with certificate fingerprints was the planned stretch goal.
- No resume: an interrupted transfer starts over.
- IPv4 only, Linux only, and discovery needs a network that allows broadcast (manual IP otherwise).
- A full-screen terminal interface was planned and deferred.

## 9. Conclusion

*(Draft, edit to taste.)* DropOff finds devices on a local network with UDP broadcast and moves files between them over TCP, using a protocol we designed and documented byte by byte. Every file is verified with SHA-256, and the app was tested on localhost, across two Linux distributions on a real Wi-Fi network, and with a deliberately misbehaving sender. The main lesson was that TCP gives a byte stream rather than messages, so every part of the program (the receiver, the error handling, even the Wireshark dissector) has to work out message boundaries itself.
