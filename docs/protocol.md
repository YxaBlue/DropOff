# DropOff protocol (version 1)

This file is the single source of truth for every byte DropOff sends. If the code and this file disagree, fix one of them on purpose and tell the team.

## 1. Overview

| Purpose | Transport | Port | Direction |
|---|---|---|---|
| Discovery | UDP broadcast and unicast reply | **45454** | Sender broadcasts `DISCOVER`, receivers reply `ANNOUNCE` |
| File transfer | TCP | **45455** | Sender connects to the receiver |

Rules for every message:

- Every message starts with a **1-byte message type** (table below).
- Multi-byte integers are unsigned and in **network byte order** (big-endian), packed field by field. Structs are never sent directly.
- Text fields are ASCII. Lines end with a single `\n` (0x0A) and never contain `\0`.
- One TCP connection carries exactly one transfer or one pairing notification. Sending a folder or pattern sends each file as its own transfer, one after another.

### Message types

| Value | Name | Transport | Sent by |
|---|---|---|---|
| 1 | `OFFER` | TCP | Sender |
| 2 | `ACCEPT` | TCP | Receiver |
| 3 | `DECLINE` | TCP | Receiver |
| 4 | `SUCCESS` | TCP | Receiver |
| 5 | `ERROR` | TCP | Receiver |
| 6 | `DISCOVER` | UDP | Sender (broadcast) |
| 7 | `ANNOUNCE` | UDP | Receiver (unicast reply) |
| 8 | `FINISH` | TCP | Sender |
| 9 | `CANCEL` | TCP | Either side |
| 10 | `CHUNK` | TCP | Sender |
| 11 | `PAIR` | TCP | Pairing device |

A type byte outside 1–11 is a protocol error and the connection is closed.

### Constants

| Name | Value | Meaning |
|---|---|---|
| `CHUNK_MAX_LEN` | 16384 | Largest `CHUNK` payload in bytes |
| `MAX_FILE_NAME_LEN` | 256 | Filename buffer, including the terminator (so at most 255 characters) |
| `MAX_NICKNAME_LEN` | 32 | Longest nickname |
| `DEVICE_ID_LEN` | 16 | Random device ID, created once and stored in `~/.dropoff/self.conf` |
| `SHA256_LEN` | 32 | SHA-256 digest length |

Nicknames use only `A–Z a–z 0–9 . _ -` so they can be printed and stored safely.

## 2. Discovery (UDP 45454)

### DISCOVER (5 bytes)

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | type = 6 |
| 1 | 4 | `discovery_id` (u32, random per search) |

The sender sends it from UDP port 45454 (bound with `SO_REUSEADDR`, so it can share the port with its own responder), with `SO_BROADCAST`, to:

1. `255.255.255.255:45454` (limited broadcast),
2. the broadcast address of every IPv4 interface that is up (for example `192.168.1.255`), because the limited broadcast only leaves through the default route,
3. `127.255.255.255:45454` (loopback broadcast), so a receiver on the same machine also answers, even when it shares the port.

### ANNOUNCE (24 + n bytes)

Sent by every running DropOff device, whatever menu it is on (it receives in the background), as a unicast reply to the source address and port of the `DISCOVER`.

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | type = 7 |
| 1 | 4 | `discovery_id` (u32, copied from the DISCOVER) |
| 5 | 16 | `device_id` |
| 21 | 2 | `tcp_port` (u16) where the device accepts transfers |
| 23 | 1 | `nick_len` (1–32) |
| 24 | n | `nickname` (`nick_len` bytes, no terminator) |

The receiver's IPv4 address is **not** in the payload. The sender uses the source address of the ANNOUNCE datagram, because a device with several interfaces cannot know which of its addresses the sender can reach.

### Sender behaviour

- Collect ANNOUNCE replies for **2 seconds**.
- Ignore datagrams that are the wrong length, the wrong type, have a different `discovery_id`, `tcp_port` 0, or an invalid nickname.
- Ignore replies with its own `device_id` (the device also answers its own DISCOVER).
- Keep one entry per `device_id` (a device can answer several broadcasts).
- Two different devices may share a nickname. Lists always show the first 8 hex digits of the device ID and mark nicknames that appear more than once. Users choose devices by list number, never by nickname.

## 3. File transfer (TCP 45455)

### Flow

```mermaid
sequenceDiagram
    participant S as Sender
    participant R as Receiver
    S->>R: TCP connect
    S->>R: OFFER (transfer_id, name, size)
    Note over R: free space check, then prompt user (60 s)
    alt accepted
        R->>S: ACCEPT
        loop until size bytes sent
            S->>R: CHUNK (length, data)
        end
        S->>R: FINISH (sha256)
        Note over R: hash saved file
        R->>S: SUCCESS or ERROR (reason)
    else declined or prompt timed out
        R->>S: DECLINE
    else cannot accept
        R->>S: ERROR (reason)
    end
```

The sender computes the SHA-256 of the file **before** connecting, so the receiver never waits for hashing.

### OFFER

| Size | Field |
|---|---|
| 1 | type = 1 |
| 4 | `transfer_id` (u32, random per transfer) |
| variable | filename, then `\n` (1–255 bytes, no `/`) |
| variable | file size as decimal ASCII digits, then `\n` (at most 31 bytes including `\n`) |

Example for `notes.txt` of 1200 bytes with transfer ID `0x1A2B3C4D`:

```
01 1A 2B 3C 4D 6E 6F 74 65 73 2E 74 78 74 0A 31 32 30 30 0A
```

The receiver keeps only the part after the last `/` and rejects `.`, `..` and empty names. It never overwrites an existing file: if the name is taken it saves as `name (1).ext`, `name (2).ext` and so on, up to `(999)`. A name starting with `.` (such as `.bashrc`) has no extension, so it becomes `.bashrc (1)`. If a copy name would be longer than 255 bytes, the stem is shortened (the extension is kept when it fits). The `transfer_id` appears in both devices' logs and is repeated in `CANCEL`.

### ACCEPT, DECLINE, SUCCESS (1 byte each)

| Size | Field |
|---|---|
| 1 | type = 2, 3 or 4 |

### CHUNK

| Size | Field |
|---|---|
| 1 | type = 10 |
| 4 | `length` (u32, 1–16384, never more than the bytes still expected) |
| `length` | file data |

A 0-byte file has no CHUNK messages; FINISH follows ACCEPT directly.

### FINISH (33 bytes)

| Size | Field |
|---|---|
| 1 | type = 8 |
| 32 | SHA-256 of the whole file |

After FINISH the sender half-closes its side (`shutdown(SHUT_WR)`).

### ERROR (2 bytes)

| Size | Field |
|---|---|
| 1 | type = 5 |
| 1 | `reason` |

| Reason | Name | When |
|---|---|---|
| 1 | `HASH_MISMATCH` | SHA-256 of the saved file differs from FINISH |
| 2 | `DISK_FULL` | Not enough free space (checked before the prompt), or a write fails with `ENOSPC` |
| 3 | `BAD_REQUEST` | Malformed OFFER, unexpected message type, invalid chunk length |
| 4 | `INTERNAL` | Receiver-side failure (cannot create the file, all names up to `(999)` taken, I/O error) |

The receiver can send ERROR instead of ACCEPT, in the middle of the transfer (for example a write fails), or instead of SUCCESS.

### CANCEL (5 bytes)

| Size | Field |
|---|---|
| 1 | type = 9 |
| 4 | `transfer_id` (u32) |

Either side can cancel (Ctrl+C in DropOff):

- The **sender** sends CANCEL while waiting for the decision or between chunks.
- The **receiver** sends CANCEL while the user is being prompted or between chunks. The sender checks for incoming bytes before each chunk.

After sending CANCEL, a device half-closes the connection and discards incoming data for up to 2 seconds before closing, so the CANCEL is not lost to a TCP reset. The receiver does the same after sending ERROR, because the sender may still be sending chunks. The receiver deletes the partial file.

## 4. Timeouts

| Where | Timeout | Result |
|---|---|---|
| Sender `connect()` | 5 s | Connection fails, rediscovery may run for paired devices |
| Receiver prompt (including waiting for another prompt to finish) | 60 s | Receiver sends DECLINE |
| Sender waiting for ACCEPT/DECLINE | 90 s | Sender gives up (longer than the prompt so the receiver normally answers first) |
| Any read or write during the transfer | 15 s | Transfer fails, partial file deleted |
| Sender waiting for SUCCESS/ERROR after FINISH | 90 s | Allows the receiver time to hash a large file |

## 5. Pairing and rediscovery

Pairing saves the device in a local address book. The only thing sent is a one-time notification, so the other device can tell it was paired (see PAIR below). The address book is `~/.dropoff/peers.conf`, one device per line:

```
nickname|device_id_hex|ipv4|port
bob|1a2b3c4d5e6f708192a3b4c5d6e7f801|192.168.1.42|45455
```

### PAIR (variable)

Sent over TCP 45455 when the user pairs with a discovered device, before the address book is written.

| Size | Field |
|---|---|
| 1 | type = 11 |
| variable | the pairing device's nickname (1–32 valid nickname characters), then `\n` |

The receiver shows `Pairing request from <nickname> (<ip>)` and replies `SUCCESS` (1 byte). An invalid nickname gets `ERROR` with reason `BAD_REQUEST`. The device that sent PAIR saves the pairing only after it receives `SUCCESS`; if the connection fails or the reply is anything else, nothing is saved. The receiver does not save the pairing and cannot decline it. There is no authentication, so any host on the network can send PAIR.

### Rediscovery

When connecting to a paired device fails, the sender runs discovery, looks for the same `device_id`, updates the stored address and nickname, and retries once.

The device's own identity is in `~/.dropoff/self.conf`:

```
nickname=alice
device_id=0f1e2d3c4b5a69788796a5b4c3d2e1f0
```

## 6. Wireshark

- Discovery: `udp.port == 45454`
- Transfer: `tcp.port == 45455`

In a transfer capture, the first payload byte of the sender's first segment is `01` (OFFER); the receiver's first byte is `02`, `03` or `05`. Each `0a` (CHUNK) is followed by a 4-byte length. A pairing connection starts with `0b` followed by the nickname and `0a`.

`tools/wireshark/dropoff.lua` decodes both ports (`tshark -X lua_script:tools/wireshark/dropoff.lua`, display filters `dropoff` and `dropoff_discovery`). Capture without a snapshot length limit (`-s`): packets cut short are skipped, so their messages are missing from the output.
