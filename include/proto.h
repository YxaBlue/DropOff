#ifndef DROPOFF_PROTO_H
#define DROPOFF_PROTO_H

/* Message types, constants and packing helpers. docs/protocol.md is the source of truth. */

#include "hash.h"
#include "net.h"
#include "util.h"

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>

#define DROPOFF_PORT 45455          /* TCP port where receivers accept transfers */
#define DISCOVERY_PORT 45454        /* UDP port for DISCOVER and ANNOUNCE */
#define MAX_FILE_NAME_LEN 256       /* Filename buffer, including the terminator */
#define SHA256_LEN SHA256_DIGEST_LEN
#define CHUNK_MAX_LEN 16384         /* Largest CHUNK payload in bytes */
#define MAX_PEERS 32                /* Largest discovered list or address book */
#define SIZE_LINE_LEN 31            /* Size line buffer: at most 30 digits, as "<digits>\n" is 31 bytes */

#define DISCOVER_LEN 5                          /* type + discovery_id */
#define ANNOUNCE_HEADER_LEN 24                  /* everything before the nickname */
#define ANNOUNCE_MAX_LEN (ANNOUNCE_HEADER_LEN + MAX_NICKNAME_LEN)

/* Timeouts from docs/protocol.md section 4 */
#define TIMEOUT_CONNECT_MS 5000     /* Sender connect() */
#define TIMEOUT_PROMPT_MS 60000     /* Receiver waiting for the user (also for another prompt) */
#define TIMEOUT_DECISION_MS 90000   /* Sender waiting for ACCEPT or DECLINE */
#define TIMEOUT_IO_MS 15000         /* Any read or write during the transfer */
#define TIMEOUT_RESULT_MS 90000     /* Sender waiting for SUCCESS after FINISH (receiver hashes) */
#define CANCEL_DRAIN_MS 2000        /* How long to discard bytes after sending CANCEL */

enum MessageType {
    OFFER = 1,          /* Offer a file for transfer */
    ACCEPT = 2,         /* Accept the offered file */
    DECLINE = 3,        /* Decline the offered file */
    SUCCESS = 4,        /* The file was saved and its checksum verified */
    ERROR = 5,          /* Report a failure, followed by a reason byte */
    DISCOVER = 6,       /* Ask DropOff devices on the network to answer */
    ANNOUNCE = 7,       /* Answer to DISCOVER with device and connection details */
    FINISH = 8,         /* End of file data, followed by the SHA-256 checksum */
    CANCEL = 9,         /* Cancel the transfer, followed by the transfer ID */
    CHUNK = 10,         /* One piece of the file, preceded by its length */
    PAIR = 11          // Notify the receiver of pairing, followed by a nickname line
};

/* Reason byte that follows every ERROR message */
enum ErrorReason {
    REASON_HASH_MISMATCH = 1,   /* The saved file does not match the sender's SHA-256 */
    REASON_DISK_FULL = 2,       /* The receiver does not have enough free space */
    REASON_BAD_REQUEST = 3,     /* The sender broke the protocol */
    REASON_INTERNAL = 4         /* The receiver failed to create, write, or read the file */
};

/* A DropOff device: this device, a discovered device, or a paired device */
struct Peer {
    char nickname[MAX_NICKNAME_LEN + 1];
    unsigned char device_id[DEVICE_ID_LEN];
    struct in_addr address;     /* IPv4 address in network byte order */
    uint16_t port;              /* TCP transfer port in host byte order */
};

/* TCP messages. All return 0 or a negative NET_* code (NET_BAD_DATA for invalid content). */
int proto_send_type(int fd, enum MessageType type);
int proto_recv_type(int fd, enum MessageType *type);
int proto_send_u32(int fd, uint32_t value);
int proto_recv_u32(int fd, uint32_t *value);
/* A whole CHUNK message (type, length, payload); length is at most CHUNK_MAX_LEN */
int proto_send_chunk(int fd, const void *data, size_t length);
int proto_send_error(int fd, enum ErrorReason reason);
int proto_recv_reason(int fd, uint8_t *reason);
int proto_send_cancel(int fd, uint32_t transfer_id);
int proto_send_pair(int fd, const char* nickname);
int proto_recv_pair(int fd, char* nickname, size_t capacity);
int proto_send_offer(int fd, uint32_t transfer_id, const char *filename, uint64_t size);
int proto_recv_offer(int fd, uint32_t *transfer_id, char *filename, size_t capacity,
                     uint64_t *size);

/* Describe an ERROR reason for the user */
const char *proto_reason_text(uint8_t reason);

/* UDP datagrams. Pack functions return the length or -1; parse functions return 0 or -1. */
int proto_pack_discover(unsigned char *buffer, uint32_t discovery_id);
int proto_parse_discover(const unsigned char *data, size_t length, uint32_t *discovery_id);
int proto_pack_announce(unsigned char *buffer, size_t capacity, uint32_t discovery_id,
                        const struct Peer *self);
int proto_parse_announce(const unsigned char *data, size_t length, uint32_t expected_id,
                         struct Peer *peer);

#endif /* DROPOFF_PROTO_H */
