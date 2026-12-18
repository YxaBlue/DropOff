#include "sender.h"
#include "discovery.h"
#include "hash.h"
#include "peers.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int connect_to_target(struct Peer *target, bool paired);
static int run_transfer(FILE *file, int fd, const char *filename, uint64_t size,
                        const unsigned char *digest);
static int cancel_transfer(int fd, uint32_t transfer_id);
static int report_incoming(int fd, uint32_t transfer_id);
static int report_decision(int fd, enum MessageType decision, uint32_t transfer_id);

int sender_send_file(struct Peer *target, bool paired, const char *path)
{
    /* Extract the filename and check that it fits in an offer */
    const char *filename = strrchr(path, '/');
    filename = filename == NULL ? path : filename + 1;
    if (filename[0] == '\0' || strlen(filename) >= MAX_FILE_NAME_LEN) {
        fprintf(stderr, "The filename is empty or longer than %d characters.\n",
                MAX_FILE_NAME_LEN - 1);
        return -1;
    }

    /* The protocol sends text as ASCII, so accents, emoji and control characters are refused */
    if (!util_is_printable_ascii(filename)) {
        fprintf(stderr, "The filename must use plain ASCII characters only. Rename the file first.\n");
        return -1;
    }

    struct stat information;
    if (stat(path, &information) < 0) {
        perror("Unable to inspect source file");
        return -1;
    }
    if (!S_ISREG(information.st_mode)) {
        fprintf(stderr, "The source path must be a regular file.\n");
        return -1;
    }

    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        perror("Unable to open source file");
        return -1;
    }

    /* Hash before connecting so the receiver never waits for it */
    unsigned char digest[SHA256_LEN];
    if (hash_file(file, digest) < 0) {
        fclose(file);
        return -1;
    }

    /* From here on Ctrl+C cancels the transfer instead of quitting the program */
    util_cancel_begin();
    net_set_cancel_base(util_cancel_count());

    int result = SENDER_UNREACHABLE;
    int fd = connect_to_target(target, paired);
    if (fd >= 0) {
        result = run_transfer(file, fd, filename, (uint64_t)information.st_size, digest);
        close(fd);
    }

    util_cancel_end();
    net_set_cancel_base(NO_CANCEL);
    fclose(file);
    return result;
}

int sender_send_files(struct Peer *target, bool paired, char *const *paths, size_t count)
{
    size_t sent = 0;
    for (size_t i = 0; i < count; i++) {
        if (count > 1)
            printf("\n(%zu of %zu) %s\n", i + 1, count, paths[i]);

        unsigned cancel_base = util_cancel_count();
        int result = sender_send_file(target, paired, paths[i]);
        if (result == 0)
            sent++;
        if (util_cancel_count() != cancel_base || result == SENDER_UNREACHABLE) {
            if (i + 1 < count)
                printf("Stopped; %zu file%s not sent.\n", count - i - 1, count - i - 1 == 1 ? "" : "s");
            break;
        }
    }

    if (count > 1)
        printf("Sent %zu of %zu files.\n", sent, count);
    return sent == count ? 0 : -1;
}

/* Connect to the receiver. For a paired device, search again if the stored address fails.
 * Returns the socket, or -1 after printing the reason. */
static int connect_to_target(struct Peer *target, bool paired)
{
    int fd = net_connect(&target->address, target->port, TIMEOUT_CONNECT_MS);
    if (fd >= 0)
        return fd;

    char address[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &target->address, address, sizeof(address)) == NULL)
        address[0] = '\0';
    fprintf(stderr, "Unable to connect to %s at %s:%u: %s.\n", target->nickname, address,
            (unsigned)target->port, net_error_text(fd));

    if (!paired || fd == NET_CANCELLED)
        return -1;

    /* A paired device may have a new address: find it by device ID and try once more */
    printf("Searching for %s on the network again...\n", target->nickname);
    struct Peer found;
    if (discovery_rediscover(target, &found) < 0) {
        fprintf(stderr, "%s did not answer. Make sure DropOff is running on it.\n", target->nickname);
        return -1;
    }

    *target = found;
    if (peers_add(target) < 0)
        fprintf(stderr, "Could not update the address book with the new address.\n");
    if (inet_ntop(AF_INET, &target->address, address, sizeof(address)) == NULL)
        address[0] = '\0';
    printf("Found %s at %s:%u. Trying again.\n", target->nickname, address, (unsigned)target->port);

    fd = net_connect(&target->address, target->port, TIMEOUT_CONNECT_MS);
    if (fd < 0) {
        fprintf(stderr, "Unable to connect to %s: %s.\n", target->nickname, net_error_text(fd));
        return -1;
    }

    return fd;
}

/* Offer the file, wait for the decision, send chunks and FINISH, and read the result */
static int run_transfer(FILE *file, int fd, const char *filename, uint64_t size,
                        const unsigned char *digest)
{
    if (fseek(file, 0, SEEK_SET) != 0) {
        perror("Unable to rewind source file");
        return -1;
    }

    /* A random ID names this transfer in both devices' logs and in CANCEL */
    uint32_t transfer_id;
    if (util_random_bytes(&transfer_id, sizeof(transfer_id)) < 0)
        return -1;

    net_set_timeout(TIMEOUT_IO_MS);
    int result = proto_send_offer(fd, transfer_id, filename, size);
    if (result != 0) {
        fprintf(stderr, "Unable to send the offer: %s.\n", net_error_text(result));
        return -1;
    }

    printf("[%08" PRIx32 "] Offered %s (%" PRIu64 " bytes). Waiting for the receiver. "
           "Press Ctrl+C to cancel.\n", transfer_id, filename, size);
    fflush(stdout);

    /* The user at the other end may take a while to answer */
    net_set_timeout(TIMEOUT_DECISION_MS);
    enum MessageType decision;
    result = proto_recv_type(fd, &decision);
    if (result == NET_CANCELLED)
        return cancel_transfer(fd, transfer_id);
    if (result != 0) {
        fprintf(stderr, "No answer from the receiver: %s.\n", net_error_text(result));
        return -1;
    }
    if (decision != ACCEPT)
        return report_decision(fd, decision, transfer_id);

    /* Send the file as CHUNK messages, checking for CANCEL or ERROR before each one */
    net_set_timeout(TIMEOUT_IO_MS);
    struct Progress progress;
    util_progress_start(&progress, "Sending", filename, transfer_id, size);
    unsigned char buffer[CHUNK_MAX_LEN];
    uint64_t sent = 0;
    while (sent < size) {
        if (net_has_data(fd) > 0) {
            util_progress_abort(&progress);
            return report_incoming(fd, transfer_id);
        }

        uint64_t left = size - sent;
        size_t wanted = left < sizeof(buffer) ? (size_t)left : sizeof(buffer);
        size_t count = fread(buffer, 1, wanted, file);
        if (count == 0) {
            util_progress_abort(&progress);
            fprintf(stderr, ferror(file) ? "Unable to read source file.\n"
                                         : "Source file ended before its declared size.\n");
            return -1;
        }

        result = proto_send_chunk(fd, buffer, count);
        if (result != 0) {
            util_progress_abort(&progress);
            if (result == NET_CANCELLED)
                return cancel_transfer(fd, transfer_id);

            /* The receiver may have sent an ERROR (such as disk full) before closing */
            if (net_has_data(fd) > 0 && report_incoming(fd, transfer_id) == -1)
                return -1;
            fprintf(stderr, "Transfer failed: %s.\n", net_error_text(result));
            return -1;
        }

        sent += count;
        util_progress_update(&progress, sent);
    }
    if (size == 0)
        util_progress_update(&progress, 0);

    /* The checksum lets the receiver prove the saved file is identical */
    result = proto_send_type(fd, FINISH);
    if (result == 0)
        result = net_send_all(fd, digest, SHA256_LEN);
    if (result == 0 && shutdown(fd, SHUT_WR) < 0)
        result = NET_ERR;
    if (result != 0) {
        fprintf(stderr, "Unable to finish the transfer: %s.\n", net_error_text(result));
        return -1;
    }

    /* The receiver hashes the saved file before answering, which can take a while */
    net_set_timeout(TIMEOUT_RESULT_MS);
    enum MessageType response;
    result = proto_recv_type(fd, &response);
    if (result != 0) {
        fprintf(stderr, "No result from the receiver: %s.\n", net_error_text(result));
        return -1;
    }

    if (response == SUCCESS) {
        printf("[%08" PRIx32 "] File sent and verified by the receiver using SHA-256.\n",
               transfer_id);
        return 0;
    }

    return report_decision(fd, response, transfer_id);
}

/* Tell the receiver we are stopping, so it can delete its partial file */
static int cancel_transfer(int fd, uint32_t transfer_id)
{
    /* The user already pressed Ctrl+C; the CANCEL itself must still go out */
    net_set_cancel_base(NO_CANCEL);
    net_set_timeout(TIMEOUT_IO_MS);
    if (proto_send_cancel(fd, transfer_id) == 0)
        net_drain_before_close(fd);

    printf("[%08" PRIx32 "] Transfer cancelled.\n", transfer_id);
    return -1;
}

/* Handle a message that arrived while sending: the receiver stopped or failed */
static int report_incoming(int fd, uint32_t transfer_id)
{
    enum MessageType message;
    int result = proto_recv_type(fd, &message);
    if (result != 0) {
        fprintf(stderr, "Transfer failed: %s.\n", net_error_text(result));
        return -1;
    }

    return report_decision(fd, message, transfer_id);
}

/* Explain a message that ends the transfer without success; always returns -1 */
static int report_decision(int fd, enum MessageType message, uint32_t transfer_id)
{
    if (message == DECLINE) {
        printf("[%08" PRIx32 "] The receiver declined the file.\n", transfer_id);
    } else if (message == CANCEL) {
        uint32_t id;
        if (proto_recv_u32(fd, &id) == 0 && id != transfer_id)
            fprintf(stderr, "The receiver cancelled a different transfer (%08" PRIx32 ").\n", id);
        printf("[%08" PRIx32 "] The receiver cancelled the transfer.\n", transfer_id);
    } else if (message == ERROR) {
        uint8_t reason;
        if (proto_recv_reason(fd, &reason) == 0)
            fprintf(stderr, "[%08" PRIx32 "] The receiver reported an error: %s.\n", transfer_id,
                    proto_reason_text(reason));
        else
            fprintf(stderr, "The receiver reported an error.\n");
    } else {
        fprintf(stderr, "The receiver sent an unexpected message.\n");
    }

    return -1;
}

int sender_pair(const struct Peer *self, const struct Peer *peer)
{
    net_set_timeout(TIMEOUT_IO_MS);
    int fd = net_connect(&peer->address, peer->port, TIMEOUT_CONNECT_MS);
    if (fd < 0) {
        fprintf(stderr, "Unable to connect to %s for pairing: %s.\n", peer->nickname,
                net_error_text(fd));
        return -1;
    }

    // Wait until the receiver has displayed the pairing notification
    int result = proto_send_pair(fd, self->nickname);
    enum MessageType response;
    if (result == 0)
        result = proto_recv_type(fd, &response);
    close(fd);
    if (result != 0) {
        fprintf(stderr, "Unable to notify %s about pairing: %s.\n", peer->nickname,
                net_error_text(result));
        return -1;
    }
    if (response != SUCCESS) {
        fprintf(stderr, "%s did not acknowledge the pairing notification.\n", peer->nickname);
        return -1;
    }

    // Remember the receiver after it acknowledges the notification
    if (peers_add(peer) < 0)
        return -1;
    printf("Paired with %s.\n", peer->nickname);
    return 0;
}
