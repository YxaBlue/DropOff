# DropOff test plan (T08)

This plan covers the test environment, the broadcast check that must pass before the demo, and the test cases for every feature. Record results in the table at the end.

## 1. Environment

| Item | Requirement |
|---|---|
| Machines | Two Linux machines (Ubuntu 22.04 or newer recommended). A VM is fine if its network adapter is **bridged**, not NAT. |
| Build tools | `sudo apt install build-essential libssl-dev` |
| Debug tools | `sudo apt install valgrind gdb wireshark` |
| Network | Phone hotspot or a small router. Campus Wi-Fi often isolates clients and drops broadcasts. |
| Firewall | `sudo ufw allow 45454/udp` and `sudo ufw allow 45455/tcp` on both machines. |

WSL2 uses a NAT network by default, so other devices cannot reach it. Use WSL2 for building and localhost tests only.

Write down for each machine: hostname, distribution, IP address (`ip -4 addr`), interface name, and firewall state (`sudo ufw status`).

## 2. Broadcast check (do this first on the demo network)

This check uses only Python 3, which Ubuntu installs by default, so it works before DropOff discovery is finished.

**Machine B (listener):**

```bash
python3 -c "
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('', 45454))
print('listening on UDP 45454')
data, addr = s.recvfrom(1024)
print('got', data, 'from', addr)
"
```

**Machine A (sender):**

```bash
python3 -c "
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
s.sendto(b'hello', ('255.255.255.255', 45454))
print('sent')
"
```

**Pass:** machine B prints `got b'hello' from ('<A's IP>', ...)`.

**If it fails:**
1. Repeat with the subnet broadcast address instead of `255.255.255.255` (for example `192.168.1.255`, shown as `brd` in `ip -4 addr`).
2. Turn off the firewall for one try: `sudo ufw disable` (turn it back on after).
3. Swap roles (B sends, A listens).
4. Switch to a phone hotspot. If broadcast still fails, the network blocks it, so use the manual IP fallback in DropOff.

Also check TCP on port 45455 with `nc -l 45455` on B and `nc <B's IP> 45455` on A.

## 3. Automated localhost tests

Run `make test` (it runs `tests/run_tests.sh`). The script starts a receiver and a sender on the same machine with a temporary `HOME`, then compares SHA-256 sums. Tests that must pass:

| ID | Case | Expected |
|---|---|---|
| A1 | Small text file | Saved, SHA-256 matches, sender prints "verified" |
| A2 | Empty (0-byte) file | Saved as an empty file |
| A3 | 5 MiB random file (many chunks) | Saved, SHA-256 matches |
| A4 | Receiver declines | Sender prints "declined", no file saved |
| A5 | Same name sent twice | Second copy is saved as `small (1).txt`, first copy is untouched (DropOff never overwrites) |
| A6 | Discovery on localhost | Sender's device list shows the receiver's nickname |
| P1 | Pairing notification | Receiver prints `Pairing request from pairer (...)`, sender prints `Paired with rx.`, `peers.conf` has the entry |

## 4. Manual test cases (two machines)

| ID | Area | Steps | Expected |
|---|---|---|---|
| M1 | Discovery | B: menu 2 (receive). A: menu 3 (discover). | A lists B with nickname, device ID, IP, and port 45455 within about 2 s. |
| M2 | Duplicate nicknames | Start two receivers with `--name same`. A discovers. | Both are listed with different device IDs and a "same nickname" note. |
| M3 | Pairing | A: menu 3, pick B. Restart A. Menu 4. | B is still listed (loaded from `~/.dropoff/peers.conf`). |
| M4 | Remove pairing | Menu 4, `r`, pick B. | B disappears and stays gone after a restart. |
| M5 | Send to paired device | A: menu 1, pick B, choose a file. B accepts. | Progress on both sides, "SHA-256 verified" on both. |
| M6 | Rediscovery | Pair B. Change B's IP (reconnect Wi-Fi or `sudo dhclient -r; sudo dhclient`). A sends to B. | A reports the connect failure, rediscovers B by device ID, updates the address book, and the transfer succeeds. |
| M7 | Manual IP | Block UDP 45454 on B. A: menu 1, `m`, enter B's IP and port. | Transfer succeeds without discovery. |
| M8 | Decline | B answers `n`. | A prints "declined". No file on B. |
| M9 | Prompt timeout | B does not answer for 60 s. | B auto-declines. A prints "declined". |
| M10 | Cancel by sender | Send a large file (1 GB). Press Ctrl+C on A mid-transfer. | A sends CANCEL. B prints "sender cancelled" and deletes the partial file. |
| M11 | Cancel by receiver | Same, but press Ctrl+C on B. | B sends CANCEL, deletes the partial file, returns to the menu. A prints "receiver cancelled". |
| M12 | Connection loss | Unplug or disable Wi-Fi on A mid-transfer. | B times out after about 15 s and deletes the partial file. |
| M13 | Disk full | Receive into a small tmpfs: `sudo mount -t tmpfs -o size=1M tmpfs /mnt/small`, send a 5 MB file. | B refuses before prompting. A prints "receiver does not have enough free disk space". |
| M14 | Concurrent transfers | Two senders (A and C) send to B at the same time. | B prompts for each offer one at a time, both transfers complete and verify. |
| M15 | Hash mismatch | Use `gdb` to flip a byte in the receive buffer, or edit the code temporarily. | B reports a hash mismatch, deletes the file, A prints the hash mismatch reason. |
| M16 | Other distribution | Repeat M5 between Ubuntu and another distribution (Fedora, Debian, Mint). | Transfer succeeds. |
| M17 | Memory | `valgrind --leak-check=full ./build/dropoff` for one send and one receive. | No leaks, no invalid reads or writes. |

## 5. Wireshark captures

Capture on the Wi-Fi or Ethernet interface (not `lo`) and save to `docs/captures/`:

| File | Filter | What it should show |
|---|---|---|
| `discovery.pcapng` | `udp.port == 45454` | DISCOVER broadcast and ANNOUNCE replies |
| `transfer.pcapng` | `tcp.port == 45455` | Handshake, OFFER, ACCEPT, CHUNKs, FINISH, SUCCESS |
| `decline.pcapng` | `tcp.port == 45455` | OFFER then DECLINE |
| `cancel.pcapng` | `tcp.port == 45455` | CHUNKs then CANCEL |
| `pair.pcapng` | `tcp.port == 45455` | PAIR then SUCCESS |

Annotate one screenshot per capture showing where each message starts (see `docs/protocol.md` for byte layouts). `docs/captures/README.md` lists what each frame shows and breaks down the bytes of each message type.

## 6. Results

| ID | Date | Tester | Machines | Result | Notes |
|---|---|---|---|---|---|
| Broadcast check | 2026-12-18 | Ron | Arch laptop (192.168.1.15) and Debian 13 homelab (192.168.1.11), same home Wi-Fi | Pass | DISCOVER reaches the other device through both 255.255.255.255 and 192.168.1.255, so the router does not isolate clients. The homelab's ufw (default DROP) dropped the ANNOUNCE replies until UDP 45454 and TCP 45455 were allowed from 192.168.1.0/24 (README, "Open the firewall"). |
| A1–A6, M3–M6, M14, R3, R4 | 2026-12-16 | Automated (`tests/run_tests.sh`, 31 checks) | One WSL2 Ubuntu machine, loopback only | Pass | Release and AddressSanitizer builds. Also covers progress output, `--name` and menu validation. |
| A1–A8, P1, M3–M6, M14, R1–R4, B1–B6, C1–C3, F1–F11 | 2026-12-18 | Automated (`make test`: 48 + 22 checks) | One WSL2 Ubuntu 24.04 machine, loopback only | Pass | Release and AddressSanitizer builds, no warnings, no sanitizer reports. |
| M1 | 2026-12-18 | Ron | Arch laptop (192.168.1.15) and Debian 13 homelab (192.168.1.11), same home Wi-Fi | Pass | Both directions: `ronmarch [150835a2] 192.168.1.15:45455` and `debian [51f7b585] 192.168.1.11:45455`. `docs/captures/discovery.pcapng` |
| M2 | 2026-12-18 | Ron | Arch laptop (192.168.1.15) and Debian 13 homelab (192.168.1.11), same home Wi-Fi | Pass | One receiver named `same` on each machine, listed as `[2141ee88]` and `[ab3d3da0]`, both marked "same name as another device". |
| M3 | 2026-12-18 | Ron | Arch laptop (192.168.1.15) and Debian 13 homelab (192.168.1.11), same home Wi-Fi | Pass | Paired from menu 3; the laptop printed "Pairing request from debian (192.168.1.11)". `docs/captures/pair.pcapng` |
| M5 | 2026-12-18 | Ron | Arch laptop (192.168.1.15) and Debian 13 homelab (192.168.1.11), same home Wi-Fi | Pass | 38893-byte file sent to the paired device; SHA-256 verified on both sides. `docs/captures/transfer.pcapng` |
| M8 | 2026-12-18 | Ron | Arch laptop (192.168.1.15) and Debian 13 homelab (192.168.1.11), same home Wi-Fi | Pass | "The receiver declined the file"; nothing saved. `docs/captures/decline.pcapng` |
| M10 | 2026-12-17 | Ron | WSL2 Arch desktop to Arch laptop over Tailscale | Pass | Sender pressed Ctrl+C at 20% of 300 MiB; the receiver deleted the partial file. |
| M11 | 2026-12-18 | Ron | Arch laptop (192.168.1.15) and Debian 13 homelab (192.168.1.11), same home Wi-Fi | Pass | Laptop pressed Ctrl+C at 10% of 20 MiB; the homelab printed "The receiver cancelled the transfer"; no partial file. `docs/captures/cancel.pcapng` |
| M16 | 2026-12-18 | Ron | Arch laptop (192.168.1.15) and Debian 13 homelab (192.168.1.11), same home Wi-Fi | Pass | No Ubuntu machine was available, so Arch (gcc 16.2) and Debian 13 (gcc 14.2). Both build without warnings and pass `make test` (46 and 22 checks). Files sent both ways with matching SHA-256; 5 MiB laptop to homelab at 22.5 MiB/s. |
| M17 | 2026-12-17 | Ron | Arch laptop | Pass | Valgrind: sender 0 errors, no leaks. Receiver no leaks; one 288-byte "possibly lost" block is the input thread still waiting for a line at exit. |
| M17 | 2026-12-18 | Valgrind 3.22 on a debug build (one send, one receive, 300 KB) | WSL2 Ubuntu 24.04, loopback | Pass with a note | No invalid reads or writes, no definite or indirect leaks, file identical. Valgrind may list the stack of the stdin reader thread as 'possibly lost' because that thread is still blocked in `read()` at exit. It is not a leak. |
| Large files | 2026-12-18 | Ron | WSL2 Arch desktop and Arch laptop | Pass | 100 MiB both ways over Tailscale (about 45 MiB/s) and 1 GiB on localhost (about 310 MiB/s); SHA-256 matches. |
