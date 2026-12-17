# Wireshark captures

Captured on 2026-12-18 on a real home LAN (Wi-Fi), with no snapshot length limit:

| Device | OS | Address | Nickname |
|---|---|---|---|
| Laptop | Arch Linux | 192.168.1.15 | `ronmarch` (`same` in the M2 round) |
| Homelab | Debian 13 | 192.168.1.11 | `debian` (`same` in the M2 round) |

Open a file with the DropOff dissector loaded:

```bash
wireshark -X lua_script:tools/wireshark/dropoff.lua docs/captures/transfer.pcapng
tshark -r docs/captures/transfer.pcapng -X lua_script:tools/wireshark/dropoff.lua
```

TCP often splits one DropOff message over several segments, or puts several messages in one. Wireshark joins them back together and shows each message on the frame where it ends. That is why some frames show only TCP.

## discovery.pcapng (22 packets)

Three searches; each one sends its DISCOVER twice, about 0.7 s apart, to both broadcast addresses. A device answers every copy it receives; the searcher keeps one entry per device ID.

| Frames | What happens |
|---|---|
| 1–8 | The homelab searches (`id=402a2afb`). The laptop answers `ANNOUNCE ronmarch, port 45455` (test M1). |
| 9–16 | The laptop searches (`id=a09358c3`). The homelab answers `ANNOUNCE debian, port 45455` (M1, other direction). |
| 17–22 | The homelab searches while both devices are named `same` (M2). Only the laptop's answer is on the Wi-Fi; the homelab answers itself over loopback. |

Bytes of frame 1 (DISCOVER) and frame 3 (ANNOUNCE):

```
06 402a2afb                                  type 6, discovery_id
07 402a2afb 150835a23d30c8ac7f78f2affe9cf665 type 7, same discovery_id, 16-byte device ID
   b18f 08 726f6e6d61726368                 tcp_port 45455, nick_len 8, "ronmarch"
```

The ANNOUNCE has no IP address in it: the searcher uses the datagram's source address.

## pair.pcapng (10 packets)

The homelab pairs with the laptop (M3).

| Frame | Message |
|---|---|
| 1–3 | TCP handshake |
| 4 | `PAIR debian`: `0b 64656269616e 0a` (type 11, nickname, newline) |
| 6 | `SUCCESS` (`04`). The laptop printed "Pairing request from debian (192.168.1.11)". |
| 7–10 | Both sides close |

## transfer.pcapng (23 packets)

A 38893-byte text file sent to the paired laptop and accepted (M5).

| Frame | Message |
|---|---|
| 1–3 | TCP handshake |
| 4 | `OFFER transfer.txt (38893 bytes)` |
| 6 | `ACCEPT` (`02`) |
| 15, 18 | `CHUNK 16384 bytes`, each reassembled from several segments |
| 19 | `CHUNK 6125 bytes, FINISH`: the last chunk and FINISH arrive in one frame |
| 21 | `SUCCESS` (`04`): the receiver's SHA-256 matched |
| 22–23 | Close |

Bytes of the OFFER in frame 4:

```
01 c80dfb5c 7472616e736665722e747874 0a 3338383933 0a
|  |        "transfer.txt"           \n "38893"    \n
|  transfer_id
type 1
```

The SHA-256 in FINISH is `9b1354225d822f59e4ee81f1168644f20157bedd9a4ca8dc775600bcd88b57a5`, which matches `sha256sum transfer.txt` on the sending side.

## decline.pcapng (11 packets)

The laptop answers `n` (M8): frame 4 `OFFER decline.txt (23 bytes)`, frame 6 `DECLINE` (`03`), then the connection closes. No CHUNK is sent.

## cancel.pcapng (34 packets, trimmed)

A 20 MiB file is accepted, then the laptop presses Ctrl+C at 10% (M11).

| Frame | Message |
|---|---|
| 4 | `OFFER cancel.bin (20971520 bytes)` |
| 6 | `ACCEPT` |
| 16–30 | The first CHUNKs |
| 31–32 | The receiver's `CANCEL`: `09` then `8f9b950d`, the transfer ID from the OFFER |
| 33–34 | Both sides close. The homelab printed "The receiver cancelled the transfer". |

The full capture is 4.9 MB, so this file keeps the sender's first 30 packets, then only packets with data or FIN from the receiver. That is why Wireshark marks frames 31–34 with "ACKed unseen segment" and "Previous segment not captured": about 2.3 MB of CHUNKs were removed between frames 30 and 31, and the sender's last bytes in frame 34 are not decoded.
