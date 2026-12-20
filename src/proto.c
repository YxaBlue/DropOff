#include "proto.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int proto_send_type(int fd, enum MessageType type)
{
    /* Encode as one byte without relying on the enum storage size */
    uint8_t value = (uint8_t)type;
    return net_send_all(fd, &value, sizeof(value));
}

int proto_recv_type(int fd, enum MessageType *type)
{
    uint8_t value;
    int result = net_recv_all(fd, &value, sizeof(value));
    if (result != 0)
        return result;

    /* Reject unknown types before the caller sees them */
    if (value < OFFER || value > PAIR)
        return NET_BAD_DATA;

    *type = (enum MessageType)value;
    return 0;
}

int proto_send_u32(int fd, uint32_t value)
{
    uint32_t wire = htonl(value);
    return net_send_all(fd, &wire, sizeof(wire));
}

int proto_recv_u32(int fd, uint32_t *value)
{
    uint32_t wire;
    int result = net_recv_all(fd, &wire, sizeof(wire));
    if (result != 0)
        return result;

    *value = ntohl(wire);
    return 0;
}

int proto_send_chunk(int fd, const void *data, size_t length)
{
    /* One write, so a cancel can never split the message */
    unsigned char message[1 + 4 + CHUNK_MAX_LEN];
    uint32_t wire = htonl((uint32_t)length);
    message[0] = (uint8_t)CHUNK;
    memcpy(message + 1, &wire, sizeof(wire));
    memcpy(message + 5, data, length);
    return net_send_all(fd, message, 5 + length);
}

int proto_send_error(int fd, enum ErrorReason reason)
{
    uint8_t value = (uint8_t)reason;
    int result = proto_send_type(fd, ERROR);
    return result != 0 ? result : net_send_all(fd, &value, sizeof(value));
}

int proto_recv_reason(int fd, uint8_t *reason)
{
    return net_recv_all(fd, reason, sizeof(*reason));
}

int proto_send_cancel(int fd, uint32_t transfer_id)
{
    int result = proto_send_type(fd, CANCEL);
    return result != 0 ? result : proto_send_u32(fd, transfer_id);
}

// Send a pairing notification with this device's nickname
int proto_send_pair(int fd, const char* nickname)
{
    if (!util_nickname_is_valid(nickname))
        return NET_BAD_DATA;

    unsigned char buffer[1 + MAX_NICKNAME_LEN + 1];
    size_t length = strlen(nickname);
    buffer[0] = (unsigned char)PAIR;
    memcpy(buffer + 1, nickname, length);
    buffer[length + 1] = '\n';
    return net_send_all(fd, buffer, length + 2);
}

// Read and validate the nickname in a pairing notification
int proto_recv_pair(int fd, char* nickname, size_t capacity)
{
    int result = net_recv_line(fd, nickname, capacity);
    if (result != 0)
        return result;
    return util_nickname_is_valid(nickname) ? 0 : NET_BAD_DATA;
}

int proto_send_offer(int fd, uint32_t transfer_id, const char *filename, uint64_t size)
{
    /* Build the whole OFFER first so it leaves in one piece */
    unsigned char buffer[1 + 4 + MAX_FILE_NAME_LEN + SIZE_LINE_LEN];
    size_t name_length = strlen(filename);
    if (name_length == 0 || name_length >= MAX_FILE_NAME_LEN || !util_is_printable_ascii(filename))
        return NET_BAD_DATA;

    size_t length = 0;
    buffer[length++] = (unsigned char)OFFER;
    uint32_t wire_id = htonl(transfer_id);
    memcpy(buffer + length, &wire_id, sizeof(wire_id));
    length += sizeof(wire_id);
    memcpy(buffer + length, filename, name_length);
    length += name_length;
    buffer[length++] = '\n';

    int written = snprintf((char *)buffer + length, sizeof(buffer) - length, "%" PRIu64 "\n", size);
    if (written < 0 || (size_t)written >= SIZE_LINE_LEN)
        return NET_BAD_DATA;
    length += (size_t)written;

    return net_send_all(fd, buffer, length);
}

int proto_recv_offer(int fd, uint32_t *transfer_id, char *filename, size_t capacity,
                     uint64_t *size)
{
    char size_line[SIZE_LINE_LEN];
    int result = proto_recv_u32(fd, transfer_id);
    if (result == 0)
        result = net_recv_line(fd, filename, capacity);
    if (result == 0)
        result = net_recv_line(fd, size_line, sizeof(size_line));
    if (result != 0)
        return result;

    /* Digits only: no sign, no spaces, no overflow */
    char *end;
    errno = 0;
    uintmax_t value = strtoumax(size_line, &end, 10);
    if (size_line[0] == '\0' || strspn(size_line, "0123456789") != strlen(size_line) ||
        errno != 0 || *end != '\0' || value > UINT64_MAX)
        return NET_BAD_DATA;

    *size = (uint64_t)value;
    return 0;
}

const char *proto_reason_text(uint8_t reason)
{
    switch (reason) {
        case REASON_HASH_MISMATCH:
            return "the saved file did not match the SHA-256 checksum";
        case REASON_DISK_FULL:
            return "the receiver does not have enough free disk space";
        case REASON_BAD_REQUEST:
            return "the receiver rejected a malformed message";
        case REASON_INTERNAL:
            return "the receiver could not create, write, or read the file";
        default:
            return "unknown reason";
    }
}

int proto_pack_discover(unsigned char *buffer, uint32_t discovery_id)
{
    buffer[0] = (unsigned char)DISCOVER;
    uint32_t wire = htonl(discovery_id);
    memcpy(buffer + 1, &wire, sizeof(wire));
    return DISCOVER_LEN;
}

int proto_parse_discover(const unsigned char *data, size_t length, uint32_t *discovery_id)
{
    if (length != DISCOVER_LEN || data[0] != DISCOVER)
        return -1;

    uint32_t wire;
    memcpy(&wire, data + 1, sizeof(wire));
    *discovery_id = ntohl(wire);
    return 0;
}

int proto_pack_announce(unsigned char *buffer, size_t capacity, uint32_t discovery_id,
                        const struct Peer *self)
{
    size_t nick_length = strlen(self->nickname);
    if (nick_length < 1 || nick_length > MAX_NICKNAME_LEN ||
        capacity < ANNOUNCE_HEADER_LEN + nick_length)
        return -1;

    buffer[0] = (unsigned char)ANNOUNCE;
    uint32_t wire_id = htonl(discovery_id);
    memcpy(buffer + 1, &wire_id, sizeof(wire_id));
    memcpy(buffer + 5, self->device_id, DEVICE_ID_LEN);
    uint16_t wire_port = htons(self->port);
    memcpy(buffer + 21, &wire_port, sizeof(wire_port));
    buffer[23] = (unsigned char)nick_length;
    memcpy(buffer + ANNOUNCE_HEADER_LEN, self->nickname, nick_length);
    return (int)(ANNOUNCE_HEADER_LEN + nick_length);
}

int proto_parse_announce(const unsigned char *data, size_t length, uint32_t expected_id,
                         struct Peer *peer)
{
    if (length < ANNOUNCE_HEADER_LEN + 1 || data[0] != ANNOUNCE)
        return -1;

    uint32_t wire_id;
    memcpy(&wire_id, data + 1, sizeof(wire_id));
    if (ntohl(wire_id) != expected_id)
        return -1;

    uint16_t wire_port;
    memcpy(&wire_port, data + 21, sizeof(wire_port));
    uint16_t port = ntohs(wire_port);
    size_t nick_length = data[23];
    if (port == 0 || nick_length < 1 || nick_length > MAX_NICKNAME_LEN ||
        length != ANNOUNCE_HEADER_LEN + nick_length)
        return -1;

    memset(peer, 0, sizeof(*peer));
    memcpy(peer->nickname, data + ANNOUNCE_HEADER_LEN, nick_length);
    peer->nickname[nick_length] = '\0';
    if (!util_nickname_is_valid(peer->nickname))
        return -1;

    memcpy(peer->device_id, data + 5, DEVICE_ID_LEN);
    peer->port = port;
    return 0;
}
