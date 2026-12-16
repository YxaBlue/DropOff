#include "peers.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SELF_FILE "self.conf"
#define PEERS_FILE "peers.conf"
#define LINE_LEN 256
#define HOST_NAME_LEN 256

static void default_nickname(char *nickname, size_t capacity);
static int save_self(const char *path, const struct Peer *self);
static int save_peers(const struct Peer *list, int count);
static int parse_peer_line(char *line, struct Peer *peer);

int peers_load_self(const char *requested_name, struct Peer *self)
{
    memset(self, 0, sizeof(*self));
    self->port = DROPOFF_PORT;
    self->address.s_addr = htonl(INADDR_ANY);

    char path[PATH_BUF_LEN];
    if (util_config_path(SELF_FILE, path, sizeof(path)) < 0)
        return -1;

    /* Read the saved nickname and device ID, ignoring lines that are invalid */
    bool have_name = false;
    bool have_id = false;
    FILE *file = fopen(path, "r");
    if (file != NULL) {
        char line[LINE_LEN];
        while (fgets(line, sizeof(line), file) != NULL) {
            line[strcspn(line, "\r\n")] = '\0';
            if (strncmp(line, "nickname=", 9) == 0 && util_nickname_is_valid(line + 9))
                have_name = util_copy_text(self->nickname, sizeof(self->nickname), line + 9) == 0;
            else if (strncmp(line, "device_id=", 10) == 0)
                have_id = util_hex_decode(line + 10, self->device_id) == 0;
        }
        fclose(file);
    } else if (errno != ENOENT) {
        perror("Unable to read ~/.dropoff/self.conf");
    }

    /* The device ID is created once and stays the same when the nickname or IP changes */
    bool changed = false;
    if (!have_id) {
        if (util_random_bytes(self->device_id, DEVICE_ID_LEN) < 0)
            return -1;
        changed = true;
    }

    /* Use the requested nickname, the saved one, or one based on the hostname */
    if (requested_name != NULL && (!have_name || strcmp(requested_name, self->nickname) != 0)) {
        if (util_copy_text(self->nickname, sizeof(self->nickname), requested_name) < 0)
            return -1;
        changed = true;
    } else if (!have_name) {
        default_nickname(self->nickname, sizeof(self->nickname));
        changed = true;
    }

    if (changed && save_self(path, self) < 0)
        fprintf(stderr, "Continuing without saving the device identity.\n");

    return 0;
}

/* Build a valid nickname from the hostname, or use "dropoff" */
static void default_nickname(char *nickname, size_t capacity)
{
    char host[HOST_NAME_LEN];
    if (gethostname(host, sizeof(host)) != 0)
        host[0] = '\0';
    host[sizeof(host) - 1] = '\0';

    /* Replace characters that nicknames do not allow and stop at the length limit */
    size_t length = 0;
    for (size_t i = 0; host[i] != '\0' && length < MAX_NICKNAME_LEN && length + 1 < capacity; i++) {
        unsigned char character = (unsigned char)host[i];
        bool allowed = isalnum(character) || character == '.' || character == '_' || character == '-';
        nickname[length++] = allowed ? (char)character : '-';
    }
    nickname[length] = '\0';

    if (length == 0)
        util_copy_text(nickname, capacity, "dropoff");
}

static int save_self(const char *path, const struct Peer *self)
{
    char hex[DEVICE_ID_HEX_LEN + 1];
    util_hex_encode(self->device_id, hex);

    FILE *file = fopen(path, "w");
    if (file == NULL) {
        perror("Unable to write ~/.dropoff/self.conf");
        return -1;
    }

    /* A failed write or close means the identity was not saved */
    int written = fprintf(file, "nickname=%s\ndevice_id=%s\n", self->nickname, hex);
    if (fclose(file) != 0 || written < 0) {
        perror("Unable to save ~/.dropoff/self.conf");
        return -1;
    }

    return 0;
}

/* Parse "nickname|device_id_hex|ipv4|port" in place; returns 0, or -1 if invalid */
static int parse_peer_line(char *line, struct Peer *peer)
{
    char *fields[4];
    char *cursor = line;
    for (int i = 0; i < 4; i++) {
        fields[i] = cursor;
        if (i < 3) {
            char *bar = strchr(cursor, '|');
            if (bar == NULL)
                return -1;
            *bar = '\0';
            cursor = bar + 1;
        }
    }

    char *end;
    errno = 0;
    long port = strtol(fields[3], &end, 10);
    if (*end != '\0' || errno != 0 || port < 1 || port > 65535)
        return -1;

    memset(peer, 0, sizeof(*peer));
    if (!util_nickname_is_valid(fields[0]) ||
        util_copy_text(peer->nickname, sizeof(peer->nickname), fields[0]) < 0 ||
        util_hex_decode(fields[1], peer->device_id) < 0 ||
        inet_pton(AF_INET, fields[2], &peer->address) != 1)
        return -1;

    peer->port = (uint16_t)port;
    return 0;
}

int peers_load(struct Peer *list, int capacity)
{
    char path[PATH_BUF_LEN];
    if (util_config_path(PEERS_FILE, path, sizeof(path)) < 0)
        return -1;

    FILE *file = fopen(path, "r");
    if (file == NULL) {
        if (errno == ENOENT)
            return 0;
        perror("Unable to read ~/.dropoff/peers.conf");
        return -1;
    }

    int count = 0;
    char line[LINE_LEN];
    while (count < capacity && fgets(line, sizeof(line), file) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        /* Skip blank, damaged, and duplicate lines instead of refusing to start */
        if (parse_peer_line(line, &list[count]) < 0)
            continue;

        bool duplicate = false;
        for (int i = 0; i < count; i++) {
            if (memcmp(list[i].device_id, list[count].device_id, DEVICE_ID_LEN) == 0)
                duplicate = true;
        }
        if (!duplicate)
            count++;
    }

    fclose(file);
    return count;
}

/* Replace peers.conf with this list, writing a temporary file first so a crash cannot lose it */
static int save_peers(const struct Peer *list, int count)
{
    char path[PATH_BUF_LEN];
    char temporary[PATH_BUF_LEN + 8];
    if (util_config_path(PEERS_FILE, path, sizeof(path)) < 0)
        return -1;
    if (snprintf(temporary, sizeof(temporary), "%s.tmp", path) >= (int)sizeof(temporary))
        return -1;

    FILE *file = fopen(temporary, "w");
    if (file == NULL) {
        perror("Unable to write ~/.dropoff/peers.conf");
        return -1;
    }

    int failed = 0;
    for (int i = 0; i < count && !failed; i++) {
        char hex[DEVICE_ID_HEX_LEN + 1];
        char address[INET_ADDRSTRLEN];
        util_hex_encode(list[i].device_id, hex);
        if (inet_ntop(AF_INET, &list[i].address, address, sizeof(address)) == NULL ||
            fprintf(file, "%s|%s|%s|%u\n", list[i].nickname, hex, address,
                    (unsigned)list[i].port) < 0)
            failed = 1;
    }

    if (fclose(file) != 0)
        failed = 1;
    if (failed || rename(temporary, path) < 0) {
        perror("Unable to save ~/.dropoff/peers.conf");
        remove(temporary);
        return -1;
    }

    return 0;
}

int peers_add(const struct Peer *peer)
{
    struct Peer list[MAX_PEERS];
    int count = peers_load(list, MAX_PEERS);
    if (count < 0)
        return -1;

    /* Same device ID means the same device, even if its nickname or address changed */
    int index = -1;
    for (int i = 0; i < count; i++) {
        if (memcmp(list[i].device_id, peer->device_id, DEVICE_ID_LEN) == 0)
            index = i;
    }
    if (index < 0) {
        if (count >= MAX_PEERS) {
            fprintf(stderr, "The address book is full (%d devices).\n", MAX_PEERS);
            return -1;
        }
        index = count++;
    }

    list[index] = *peer;
    return save_peers(list, count);
}

int peers_remove(const unsigned char device_id[DEVICE_ID_LEN])
{
    struct Peer list[MAX_PEERS];
    int count = peers_load(list, MAX_PEERS);
    if (count < 0)
        return -1;

    for (int i = 0; i < count; i++) {
        if (memcmp(list[i].device_id, device_id, DEVICE_ID_LEN) == 0) {
            memmove(&list[i], &list[i + 1], (size_t)(count - i - 1) * sizeof(list[0]));
            return save_peers(list, count - 1);
        }
    }

    return -1;
}
