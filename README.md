# DropOff

A peer-to-peer file transfer app for devices on the same local network, inspired by AirDrop and LocalSend. Written in C (C11) for Linux using raw POSIX sockets: UDP broadcast for discovery, TCP for the file transfer, SHA-256 to verify every file.

Course project for [course name]. Team: [M1], [M2], [M3], [M4], [M5].

---

## 1. What it does

1. **Discover:** a device broadcasts `DISCOVER` over UDP; other DropOff devices answer with `ANNOUNCE` (nickname, device ID, TCP port, IPv4).
2. **Pair:** you pick a discovered device by nickname and it is saved to a local address book, so later transfers skip discovery.
3. **Send:** the sender opens a TCP connection and sends `OFFER` (file name and size). The receiver is prompted and replies `ACCEPT` or `DECLINE`.
4. **Transfer:** the file moves in chunks, with live progress on both sides.
5. **Verify:** the sender ends with `FINISH` (SHA-256). The receiver re-hashes the file and replies `SUCCESS` or `ERROR`.

Scope notes:
- Linux to Linux only (developed on Ubuntu; other distributions that have gcc and OpenSSL should work).
- Encryption (TLS) is **not** required by the instructor. It is a stretch goal only.
- No high-level file-transfer or networking libraries. Sockets only.

### TODO

- [x] Connect the menu options to sending and receiving
- [x] Connect the menu option to pairing
- [x] Set a device nickname and handle duplicate nicknames
- [x] Define transfer message types, framing, TCP port, and `SUCCESS` / `ERROR` results
- [x] Define discovery message framing and UDP port
- [x] Broadcast `DISCOVER` over UDP and reply with `ANNOUNCE`
- [x] Display discovered devices and let the user select one to pair
- [x] Save paired devices to disk and load them on startup
- [x] List paired devices and remove a pairing
- [x] Rediscover a paired device when its address changes
- [x] Allow a manual IPv4 address and port when discovery is unavailable
- [x] Select a file and check that it can be read
- [x] Select a recipient instead of using the temporary localhost address
- [x] Listen for incoming TCP connections
- [x] Exchange `OFFER`, `ACCEPT`, and `DECLINE` messages
- [x] Send and receive file chunks, handling partial socket reads and writes
- [x] Show transfer progress on both devices
- [x] Save incoming files with safe filenames without overwriting existing files
- [x] Check available disk space before accepting a file (needs manual test M13)
- [x] Verify SHA-256 checksums and exchange `FINISH`, `SUCCESS`, or `ERROR`
- [x] Support cancelling a transfer with `CANCEL`
- [x] Handle detected connection loss and file errors, removing incomplete or unverified files
- [x] Add timeouts to detect stalled connections (needs manual tests M9, M12)
- [x] Support listening and multiple transfers concurrently with pthreads
- [ ] Add TLS encryption (optional)
- [x] Test empty, small, and multi-chunk files, declined transfers, checksum mismatches,
  and incomplete transfers on localhost
- [x] Test cancelled transfers and remaining failure cases
- [x] Verify transfers between two Linux machines
- [x] Capture discovery and transfer traffic in Wireshark (protocol is documented)

---

## 2. Setup

### Requirements (Ubuntu / Debian)

```bash
sudo apt update
sudo apt install build-essential git libssl-dev valgrind gdb wireshark
```

Fedora: `sudo dnf install gcc make git openssl-devel valgrind gdb wireshark`

Windows or macOS teammates: use a Linux VM with a **bridged** network adapter (NAT mode hides the VM from other devices). WSL2 networking often blocks broadcast, so avoid it for testing discovery.

### Clone and build

```bash
git clone [repo URL]
cd dropoff
make            # normal build  -> build/dropoff
make debug      # -g -O0 build for GDB
make asan       # AddressSanitizer build, use while developing
make clean
```

### Open the firewall (both devices)

```bash
sudo ufw allow 45454/udp   # discovery
sudo ufw allow 45455/tcp   # transfer
```

If you use `firewalld` or `nftables`, open the same ports there. Many "it works on my laptop but not yours" problems are the firewall.

### Network

Use a network that allows device-to-device traffic. Campus Wi-Fi often has client isolation, which blocks broadcast. A **phone hotspot** or a small router works. If discovery is blocked, use the manual fallback (menu `1`, then `m`, or `connect <ip> [port]`).

---

## 3. Running it

Run on two machines on the same network:

```bash
./build/dropoff --name alice
./build/dropoff --name bob
```

As soon as it starts, DropOff receives in the background: it answers discovery and accepts senders while you do anything else. If port 45455 is already taken (for example by a second DropOff on the same machine), it says so and can still send.

In a terminal it runs full screen. The top shows the current screen, the middle a progress bar for each running transfer (sending and receiving), and the bottom an activity log and the keys you can press. Move with the arrow keys and press Enter, or use the shortcut letters:

| Screen | Keys |
|---|---|
| Main menu | `s` Send a file, `d` Discover devices, `p` Paired devices, `q` Quit (Esc asks first) |
| Send a file | Pick a paired device, *Search the network...*, or *Type an IP address...* (add a port after a space if needed). Then type a file, a folder (every file inside is sent) or a pattern such as `~/pics/*.jpg`. Tab completes the path. |
| Discover devices | Lists the devices that answer. Enter pairs with one. |
| Paired devices | Enter sends a file to the device, `r` removes it (asks first), `d` discovers more. |
| Incoming file | A box pops up over any screen: `y` accepts, `n` declines. It declines on its own after 60 s. |

Esc goes back. Each file is offered separately, and incoming files keep arriving while you send.

`--plain` uses the numbered text menu instead (`1` send, `2` wait for files, `3` discover, `4` paired devices, `0` exit). It is also used when input or output is not a terminal (scripts and the tests) or the window is smaller than 60×16.

`--name <nickname>` sets and saves this device's nickname. Without it, the saved name (or the hostname) is used.

Ctrl+C cancels every transfer running on this device (sending and receiving). When nothing is running, it quits.

Files are saved to `~/DropOff/` by default. If a name is taken, the new file is saved as `name (1).ext`. Settings and the address book live in `~/.dropoff/`.

---

## 4. Repository map

```
dropoff/
├── README.md          this file
├── Makefile           build targets: all, debug, asan, test, clean
├── docs/
│   ├── protocol.md    protocol spec: the single source of truth (M1)
│   ├── test-plan.md   test cases and recorded results
│   ├── demo-script.md step-by-step live demo, with fallbacks
│   ├── captures/      Wireshark .pcapng files and annotated screenshots
│   └── report/        report drafts, test results
├── include/           header files, one per module
├── src/               C source files, one per module
├── tests/             test scripts and sample files
└── build/             compiled output (git-ignored)
```

### Modules and owners

| Module | Files | Owner | Purpose |
|---|---|---|---|
| Protocol spec | `docs/protocol.md` | M1 | Message formats, ports, error codes |
| Discovery | `discovery.c/.h` | M1 | DISCOVER/ANNOUNCE, peer list, rediscovery |
| Sender | `sender.c/.h` | M2 | TCP client, OFFER, chunk loop, FINISH, CANCEL |
| File selection | `files.c/.h` | M3 | Expand a file, folder or pattern into the files to send |
| Receiver | `receiver.c/.h` | M3 | TCP listener (pthreads), prompt, save file, safe names, disk check |
| Framing | `proto.c/.h`, `net.c/.h` | M4 | Header pack/unpack, `send_all` / `recv_all` |
| Integrity and pairing | `hash.c/.h`, `peers.c/.h` | M4 | SHA-256, address book on disk |
| CLI and build | `main.c`, `cli.c/.h`, `Makefile` | M5 | Commands, integration, Makefile |
| Keyboard input | `input.c/.h` | M3 | One reader thread for stdin, so the menu and incoming-file questions share the keyboard |
| Full-screen interface | `ui.c/.h`, `tui.c/.h`, `term.c/.h` | M3 | Screens, transfer bars, activity log and the incoming-file box; `term.c` reads raw keys |
| Tests and docs | `tests/`, `docs/` | M5 | Test plan, Wireshark, report, demo. `make test` runs `run_tests.sh` and `failure_tests.sh` (receiver failures, using `fake_sender.c`) |

Task assignments and progress are in the **DropOff Task Tracker** spreadsheet. Task IDs look like `T07`.

---

## 5. Team workflow

- **Spec first.** If a message format changes, edit `docs/protocol.md` first and tell everyone. Never change a wire format only in code.
- **Own your module.** Do not edit another person's module. Ask the owner, or open a pull request they review.
- **Branch per task:** `git checkout -b T12-chunk-send`. Do not commit directly to `main`.
- **Commit messages:** `T12: send file in 64 KiB chunks`. Small, frequent commits.
- **Pull requests:** another teammate reviews. M5 merges and runs the integration build.
- **Merge daily.** Integration problems grow when branches live for days.
- **Before opening a PR:**
  ```bash
  make asan && ./tests/run_tests.sh     # no warnings, no sanitizer errors
  ```
- **Daily check-in:** 10 minutes. Say what is done, what is next, what is blocked. Update the tracker.

---

## 6. Code rules (short version)

- Use fixed-width types (`uint16_t`, `uint32_t`, `uint64_t`) and network byte order (`htons`, `htonl`) for everything on the wire.
- **Never send a raw `struct`.** Write fields into a buffer one by one.
- TCP is a byte stream. Always use `recv_all` / `send_all` from `net.c`, never a bare `recv()` or `send()` for protocol data.
- Check every return value (`socket`, `bind`, `recv`, `fopen`, `malloc`).
- Bounded buffers only: `snprintf`, never `sprintf` or `strcpy`.
- Strip path components from incoming file names (`../../x` becomes `x`).
- Compiler flags: `-std=c11 -Wall -Wextra`. Fix warnings, do not ignore them.
- Free what you allocate and close every file descriptor. `make asan` and Valgrind must be clean.

---

## 7. Testing and debugging

```bash
make test                         # runs tests/run_tests.sh
valgrind --leak-check=full ./build/dropoff --name test
sha256sum original.bin received.bin   # should match
```

Wireshark filters:
- Discovery: `udp.port == 45454`
- Transfer: `tcp.port == 45455`

To see DropOff messages decoded (OFFER, CHUNK, ERROR reason, nicknames) instead of raw bytes, load the plugin: `wireshark -X lua_script:tools/wireshark/dropoff.lua` (or copy it to `~/.local/lib/wireshark/plugins/`). Then filter with `dropoff` or `dropoff_discovery`.

Capture on the interface connected to your hotspot or router (not `lo`), and save captures to `docs/captures/`. Test scenarios to cover: small and large files, 0-byte file, decline, cancel mid-transfer, unplug network mid-transfer, disk full, corrupted file (hash mismatch), two transfers at once, and Ubuntu to another distribution.

---

## 8. Troubleshooting

| Problem | Likely cause and fix |
|---|---|
| No devices found | Firewall blocks UDP 45454, or the network isolates clients. Open the ports, or try a phone hotspot. |
| Device found but connection fails | TCP port blocked, or stale IP. Re-run `discover`. |
| VM is never discovered | VM adapter is NAT. Switch it to **bridged**. |
| `fatal error: openssl/evp.h: No such file` | Install `libssl-dev` (or `openssl-devel` on Fedora). |
| Program dies with no message when peer disconnects | `SIGPIPE`. Use `send(..., MSG_NOSIGNAL)`. |
| File saved but SHA mismatch | Usually a partial `recv()` bug. Check that chunks are read with `recv_all`. |
| "Address already in use" after a crash | Wait a moment, or set `SO_REUSEADDR` before `bind()`. |

---

## 9. References

- LocalSend protocol v2.2: https://github.com/localsend/protocol
- Apple Inc. (2021). AirDrop security. https://support.apple.com/guide/security/sec2261183f4
- Beej's Guide to Network Programming: https://beej.us/guide/bgnet/
