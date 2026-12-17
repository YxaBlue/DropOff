# DropOff: `test` branch documentation

Snapshot of the `test` branch at commit `646dda5` (merge of PR #6, `fix/testing-followups`, 2026-12-18). This file describes what the branch contains, how it works, and where it still differs from the written spec. It does not replace `docs/protocol.md` (wire format) or `docs/test-plan.md` (test cases).

## 1. Summary

`test` is the integration branch. It is `main` plus all feature work to date: discovery, pairing, sending, background receiving, verification, cancel and timeouts, and the automated test suites. Compared with `main` it adds about 4,800 lines across 39 files (about 3,200 lines of C in `src/`).

| Area | State on `test` |
|---|---|
| Language and build | C11, gcc, POSIX sockets, pthreads, OpenSSL EVP (SHA-256) |
| Platform | Linux only |
| Discovery | UDP broadcast `DISCOVER` / unicast `ANNOUNCE`, port 45454 |
| Transfer | TCP, port 45455, one transfer per connection, 16 KiB chunks |
| Integrity | SHA-256 computed by the sender before connecting, re-computed by the receiver |
| Concurrency | Receiver handles each connection in its own thread; prompts are shown one at a time |
| Encryption | None (TLS is an optional stretch goal, not done) |

### Branch history (oldest to newest, grouped)

1. **Core transfer:** basic send and receive, SHA-256 verification (`3330cd9`, `7adf148`).
2. **Protocol and discovery:** protocol spec, transfer ID, `CHUNK` framing, `ERROR` reasons, discovery, pairing, cancel, timeouts, threaded receiver (`ee1f172`, `fbab9f9`).
3. **Tests:** localhost suite and a fake sender that breaks the protocol on purpose (`44b24db`, `a9a4735`).
4. **Background receiving (PR #2):** the receiver runs from startup, keyboard input moved to its own module (`06973dd`, `deb7f5a`).
5. **Transfer improvements (PR #3):** speed and time-left in progress, `name (1).ext` for duplicates, folder and pattern sends, Wireshark dissector (`205ec02`, `8632215`, `e5d909b`, `a83a91f`).
6. **Testing follow-ups (PR #6):** input and discovery fixes, long-name handling, dissector fixes, spec updates, and pairing notification (`de220a5` through `2f6daed`).

## 2. Repository layout

```
Makefile                     targets: all, debug, asan, test, clean
README.md                    setup, usage, team workflow, troubleshooting
docs/protocol.md             wire protocol (source of truth)
docs/test-plan.md            environment, broadcast check, automated and manual cases
docs/test-branch.md          this file
include/*.h  src/*.c         one header and source file per module
tests/run_tests.sh           localhost tests (31+ checks)
tests/failure_tests.sh       receiver failure tests using fake_sender
tests/fake_sender.c          a sender that misbehaves on purpose
tests/harness.sh             shared helpers for both test scripts
tools/wireshark/dropoff.lua  Wireshark dissector for both ports
```

## 3. Modules

| Module | Responsibility |
|---|---|
| `main.c` | Parses `--name` and `--help`, validates the nickname, installs signal handlers, loads this device's identity, calls `cli_run`. |
| `cli.c` | Main menu (1 send, 2 wait, 3 discover, 4 paired devices, 0 exit), target selection (paired, discovered or manual IP), pairing. |
| `discovery.c` | Broadcast `DISCOVER` and collect `ANNOUNCE` for 2 s; rediscover a paired device by device ID; background responder thread. |
| `peers.c` | `~/.dropoff/self.conf` (nickname and device ID) and `~/.dropoff/peers.conf` (address book). |
| `files.c` | Expands a file, folder (recursive) or glob pattern into a sorted list, up to `FILES_MAX` (1000). Reports unreadable entries. |
| `sender.c` | Connect (5 s timeout), `OFFER`, chunk loop, `FINISH`, wait for result. Retries once after rediscovery for paired devices. Folder sends are one transfer per file; a declined file does not stop the rest. |
| `receiver.c` | Listener and accept thread, one thread per connection, disk-space check, prompt (60 s), safe filenames, chunk receive, hash verify, partial-file cleanup. Handles `PAIR` notifications. |
| `input.c` | Single stdin reader thread shared by the menu and incoming-file questions; prompts for questions take priority over the menu and stale typeahead is discarded. |
| `proto.c`, `net.c` | Message packing and parsing; `net_send_all` / `net_recv_all` / `net_recv_line`, timeouts, connect with timeout, drain-before-close. |
| `hash.c` | SHA-256 of a file through OpenSSL EVP. |
| `util.c` | Nickname and filename validation, free-path generation (`name (1).ext`), free disk space, cancel counter and signal handling, progress display. |

## 4. How it behaves

**Startup.** DropOff starts receiving immediately, so it answers discovery and accepts senders while the user is at the menu or sending. If port 45455 is taken (for example a second copy on the same machine), it says so and still works as a sender.

**Sending.** The sender hashes the file first, connects, sends `OFFER`, waits up to 90 s for `ACCEPT` or `DECLINE`, streams `CHUNK` messages, sends `FINISH` with the hash, and waits up to 90 s for `SUCCESS` or `ERROR`. Only a `SUCCESS` counts as verified. Filenames must be printable ASCII, 1 to 255 characters.

**Receiving.** The receiver sanitizes the name, checks free space, asks the user (`y/n`, 60 s), writes the file, re-hashes it, and replies. On any failure, cancel or timeout it deletes the partial file. Existing files are never overwritten.

**Cancel.** Ctrl+C cancels every running transfer on the device; with nothing running it quits. After `CANCEL` or `ERROR` a side half-closes and drains for up to 2 s so the message is not lost to a TCP reset.

**Timeouts.** Connect 5 s, prompt 60 s, decision 90 s, any I/O 15 s, result 90 s.

**Files on disk.** Received files go to `~/DropOff/`. Settings and the address book are in `~/.dropoff/`.

## 5. Build and run

```bash
make            # build/dropoff
make debug      # -g -O0
make asan       # AddressSanitizer
make test       # builds, then runs run_tests.sh and failure_tests.sh
make clean

./build/dropoff --name alice
```

Dependencies: `build-essential`, `libssl-dev`. Open UDP 45454 and TCP 45455 on both machines.

## 6. Tests on this branch

**`tests/run_tests.sh`** (localhost, temporary `HOME` per process, about 31 checks): A1 to A8 (small, empty, 5 MiB, declined, duplicate name, discovery, 255-character name, non-ASCII name), concurrent senders (M14), pairing, rediscovery after a broken stored port (M3 to M6), cancel by receiver and sender (R3, R4), background receiving, send to self, folder and pattern sends (B1 to B6), and command-line checks (C1 to C3).

**`tests/failure_tests.sh`** (about 20 s, because of the 15 s I/O timeout), driven by `tests/fake_sender.c`: F1 disk full, F2 message before `OFFER`, F3 name `..`, F4 path traversal (`../../escape.txt` saved safely inside `~/DropOff`), F5 hash mismatch, F6 oversized chunk, F7 sender cancel, F8 dropped connection, F9 stalled sender, F10 receiver still works afterwards, F11 no sanitizer reports.

Not covered by automation (see `docs/test-plan.md` section 4): two-machine discovery and transfer (M1, M2, M7 to M13, M16), memory check with Valgrind (M17), and the Wireshark captures.

**Tooling:** `tools/wireshark/dropoff.lua` decodes both ports (display filters `dropoff` and `dropoff_discovery`). Capture without a snapshot length limit; truncated packets are skipped.

## 7. Known gaps and inconsistencies

These were found while reading the branch. None were changed as part of this document.

1. **`PAIR` is not in the spec.** `include/proto.h` defines `PAIR = 11`, and `proto.c`, `cli.c` and `receiver.c` use it: when pairing, the sender connects, sends `0x0B` + nickname + `\n`, and the receiver prints "Pairing request from ..." and replies `SUCCESS`. `docs/protocol.md` still says valid types are 1 to 10 and that pairing "has no wire message". Per the team rule (spec first), the spec should be updated.
2. **The Wireshark dissector already decodes `PAIR`** (`tools/wireshark/dropoff.lua`), so only the written spec is behind.
3. **No automated test for the `PAIR` flow.** `run_tests.sh` pairs through menu 3, which now sends `PAIR`, so it is exercised indirectly, but no test checks for the "Pairing request from" line or a refused pairing.
4. **`PAIR` is unauthenticated.** Any host can make a receiver print a pairing request; the receiver cannot decline it, and the pair is saved only on the sender side. This is fine for the course scope but worth stating in the report.
5. **Style drift in new code.** The `PAIR` additions use `//` comments and `char* name` spacing, while the rest of the code uses `/* */` and `char *name`.
6. **README is partly stale.** Its TODO list still has unchecked items that this document does not confirm (cancel tests on two machines, two-machine verification, captures, TLS), and the module table does not mention pairing notification. The README also says `make test` runs only `run_tests.sh` in one place (section 7) while the Makefile runs both scripts.
7. **Results table is nearly empty.** `docs/test-plan.md` section 6 records only the 2026-12-16 loopback run; no two-machine results are recorded yet.
8. **Spec files carry a "DO NOT MODIFY THIS" first line** (`docs/protocol.md`, `docs/test-plan.md`). Items 1 and 7 need that to be lifted or confirmed with the owner before editing.

## 8. Suggested next steps

1. Update `docs/protocol.md` with the `PAIR` message (type 11, nickname line, `SUCCESS` reply).
2. Add an automated test for pairing notification.
3. Run the two-machine manual tests (M1, M2, M7 to M13, M16) and record them in the test plan.
4. Capture the four Wireshark files into `docs/captures/`.
5. Run `make asan` and Valgrind (M17) on the current branch tip.
