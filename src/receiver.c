#include "receiver.h"
#include "discovery.h"
#include "input.h"
#include "ui.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define LISTEN_BACKLOG 16
#define CREATE_ATTEMPTS 5       /* Tries when another transfer takes the same name */
#define WAIT_POLL_MS 200        /* Stop and Ctrl+C check interval */

/* One connection handed from the accept loop to its thread */
struct Connection {
    int fd;
    struct in_addr sender;
};

/* The decision of the user about one offer */
enum Answer {
    ANSWER_ACCEPT,
    ANSWER_DECLINE,
    ANSWER_TIMEOUT,
    ANSWER_CANCELLED
};

static char receive_dir[PATH_BUF_LEN];

static int listener = -1;
static pthread_t accept_thread;
static atomic_bool accept_stop_requested;
static bool running = false;

/* Only one offer is shown to the user at a time, since they all read the same keyboard */
static pthread_mutex_t prompt_lock = PTHREAD_MUTEX_INITIALIZER;

/* Number of transfers being handled, so Ctrl+C knows whether it means "cancel" or "stop" */
static pthread_mutex_t active_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t active_idle = PTHREAD_COND_INITIALIZER;
static int active_count = 0;

static void *accept_senders(void *argument);
static void *handle_connection(void *argument);
static void receive_transfer(int fd, const struct in_addr *sender);
static enum Answer ask_user(uint32_t transfer_id, const char *filename, uint64_t size,
                            const char *path, const struct in_addr *sender, unsigned cancel_base);
static int lock_prompt(long timeout_ms, unsigned cancel_base);
static int receive_chunks(int fd, FILE *file, const char *filename, uint32_t transfer_id,
                          uint64_t size);
static int verify_file(int fd, FILE *file, uint32_t transfer_id);
static int active_get(void);
static void active_change(int delta);
static void cancel_to_sender(int fd, uint32_t transfer_id);
static void error_to_sender(int fd, enum ErrorReason reason);

int receiver_start(const struct Peer *self)
{
    if (running)
        return 0;
    if (util_receive_dir(receive_dir, sizeof(receive_dir)) < 0)
        return -1;

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        perror("Unable to create socket");
        return -1;
    }

    /* Allow the port to be reused right after a previous run ended */
    int reuse = 1;
    if (setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        perror("Unable to reuse port");
        close(sock);
        return -1;
    }

    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(DROPOFF_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY)
    };
    if (bind(sock, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(sock, LISTEN_BACKLOG) < 0) {
        if (errno == EADDRINUSE)
            fprintf(stderr, "Port %d is in use (is DropOff already running?), so this device "
                    "can send files but not receive them.\n", DROPOFF_PORT);
        else
            perror("Unable to listen to port");
        close(sock);
        return -1;
    }

    listener = sock;
    atomic_store(&accept_stop_requested, false);
    if (util_start_thread(accept_senders, NULL, false, &accept_thread) < 0) {
        close(listener);
        listener = -1;
        return -1;
    }
    running = true;

    if (discovery_responder_start(self) < 0)
        fprintf(stderr, "Senders will not discover this device; they can still connect by IP.\n");

    printf("Receiving files in the background as \"%s\" on port %d. Files are saved to %s.\n",
           self->nickname, DROPOFF_PORT, receive_dir);
    return 0;
}

void receiver_stop(void)
{
    if (!running)
        return;

    atomic_store(&accept_stop_requested, true);
    pthread_join(accept_thread, NULL);
    close(listener);
    listener = -1;
    discovery_responder_stop();

    int active = active_get();
    if (active > 0) {
        printf("Waiting for %d incoming transfer%s to finish. Press Ctrl+C to cancel.\n", active,
               active == 1 ? "" : "s");
        util_cancel_begin();
        pthread_mutex_lock(&active_lock);
        while (active_count > 0)
            pthread_cond_wait(&active_idle, &active_lock);
        pthread_mutex_unlock(&active_lock);
        util_cancel_end();
    }
    running = false;
}

int receiver_wait(const struct Peer *self)
{
    if (receiver_start(self) < 0)
        return -1;

    printf("Listening on port %d as \"%s\". Files are saved to %s.\n"
           "Press Ctrl+C to go back to the menu.\n", DROPOFF_PORT, self->nickname,
           receive_dir);
    fflush(stdout);

    util_cancel_begin();
    unsigned cancel_base = util_cancel_count();
    while (true) {
        /* Ctrl+C: cancel running transfers (their threads see it too), or stop if none run */
        if (util_cancel_count() != cancel_base) {
            if (active_get() == 0)
                break;
            cancel_base = util_cancel_count();
        }

        struct timespec pause = { .tv_sec = 0, .tv_nsec = WAIT_POLL_MS * 1000 * 1000 };
        nanosleep(&pause, NULL);
    }
    util_cancel_end();

    printf("Stopped waiting. Files are still received in the background.\n");
    return 0;
}

/* One thread per connection */
static void *accept_senders(void *argument)
{
    (void)argument;
    while (!atomic_load(&accept_stop_requested)) {
        struct pollfd waiting = { .fd = listener, .events = POLLIN };
        int ready = poll(&waiting, 1, WAIT_POLL_MS);
        if (ready < 0) {
            if (errno != EINTR)
                perror("Unable to wait for senders");
            continue;
        }
        if (ready == 0)
            continue;

        struct sockaddr_in source;
        socklen_t source_length = sizeof(source);
        int fd = accept(listener, (struct sockaddr *)&source, &source_length);
        if (fd < 0) {
            if (errno != EINTR && errno != EAGAIN && errno != ECONNABORTED)
                perror("Unable to accept sender connection");
            continue;
        }

        struct Connection *connection = malloc(sizeof(*connection));
        if (connection == NULL) {
            fprintf(stderr, "Out of memory; dropping a connection.\n");
            close(fd);
            continue;
        }
        connection->fd = fd;
        connection->sender = source.sin_addr;

        /* Count before the thread starts so Ctrl+C and receiver_stop can't miss it */
        active_change(1);
        util_cancel_begin();
        if (util_start_thread(handle_connection, connection, true, NULL) < 0) {
            util_cancel_end();
            active_change(-1);
            close(fd);
            free(connection);
        }
    }

    return NULL;
}

static int active_get(void)
{
    pthread_mutex_lock(&active_lock);
    int count = active_count;
    pthread_mutex_unlock(&active_lock);
    return count;
}

static void active_change(int delta)
{
    pthread_mutex_lock(&active_lock);
    active_count += delta;
    if (active_count == 0)
        pthread_cond_broadcast(&active_idle);
    pthread_mutex_unlock(&active_lock);
}

static void *handle_connection(void *argument)
{
    struct Connection connection = *(struct Connection *)argument;
    free(argument);

    /* This transfer is cancelled by a Ctrl+C that arrives after it started */
    net_set_cancel_base(util_cancel_count());
    net_set_timeout(TIMEOUT_IO_MS);

    receive_transfer(connection.fd, &connection.sender);
    close(connection.fd);
    util_cancel_end();
    active_change(-1);
    return NULL;
}

// Handle a pairing notification or an incoming file
static void receive_transfer(int fd, const struct in_addr *sender)
{
    unsigned cancel_base = util_cancel_count();
    net_set_cancel_base(cancel_base);

    enum MessageType message;
    int result = proto_recv_type(fd, &message);
    if (result != 0)
        return;

    // Show the host that wants to pair with this device
    if (message == PAIR) {
        char nickname[MAX_NICKNAME_LEN + 1];
        result = proto_recv_pair(fd, nickname, sizeof(nickname));
        if (result != 0) {
            if (result == NET_BAD_DATA)
                error_to_sender(fd, REASON_BAD_REQUEST);
            return;
        }

        char address[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, sender, address, sizeof(address)) == NULL)
            strcpy(address, "unknown address");
        printf("\nPairing request from %s (%s).\n", nickname, address);
        fflush(stdout);
        proto_send_type(fd, SUCCESS);
        return;
    }

    if (message != OFFER) {
        fprintf(stderr, "Expected an OFFER or PAIR message.\n");
        error_to_sender(fd, REASON_BAD_REQUEST);
        return;
    }

    uint32_t transfer_id;
    uint64_t size;
    char offered[MAX_FILE_NAME_LEN];
    result = proto_recv_offer(fd, &transfer_id, offered, sizeof(offered), &size);
    if (result != 0) {
        if (result == NET_BAD_DATA) {
            fprintf(stderr, "The sender sent an invalid offer.\n");
            error_to_sender(fd, REASON_BAD_REQUEST);
        }
        return;
    }

    /* Keep only the filename so the sender cannot choose another directory */
    char filename[MAX_FILE_NAME_LEN];
    char path[PATH_BUF_LEN];
    if (util_sanitize_filename(offered, filename, sizeof(filename)) < 0) {
        fprintf(stderr, "The sender offered an invalid filename.\n");
        error_to_sender(fd, REASON_BAD_REQUEST);
        return;
    }
    if (util_free_path(receive_dir, filename, path, sizeof(path)) < 0) {
        fprintf(stderr, "No free name to save %s.\n", filename);
        error_to_sender(fd, REASON_INTERNAL);
        return;
    }

    /* Refuse before bothering the user if the file cannot fit */
    uint64_t free_bytes;
    if (util_free_space(receive_dir, &free_bytes) < 0) {
        error_to_sender(fd, REASON_INTERNAL);
        return;
    }
    if (size > free_bytes) {
        printf("[%08" PRIx32 "] Refused %s: needs %" PRIu64 " bytes but only %" PRIu64
               " are free.\n", transfer_id, filename, size, free_bytes);
        error_to_sender(fd, REASON_DISK_FULL);
        return;
    }

    enum Answer answer = ask_user(transfer_id, filename, size, path, sender, cancel_base);
    if (answer == ANSWER_CANCELLED) {
        printf("[%08" PRIx32 "] Cancelled.\n", transfer_id);
        cancel_to_sender(fd, transfer_id);
        return;
    }
    if (answer != ANSWER_ACCEPT) {
        printf("[%08" PRIx32 "] %s.\n", transfer_id,
               answer == ANSWER_TIMEOUT ? "No answer in time, so the file was declined"
                                        : "File declined");
        proto_send_type(fd, DECLINE);
        return;
    }

    /* "x" never replaces a file; if another transfer just took the name, use the next one */
    FILE *file = NULL;
    for (int attempt = 0; attempt < CREATE_ATTEMPTS && file == NULL; attempt++) {
        file = fopen(path, "w+bx");
        if (file == NULL &&
            (errno != EEXIST || util_free_path(receive_dir, filename, path, sizeof(path)) < 0))
            break;
    }
    if (file == NULL) {
        fprintf(stderr, "[%08" PRIx32 "] Unable to create %s: %s\n", transfer_id, path,
                strerror(errno));
        error_to_sender(fd, REASON_INTERNAL);
        return;
    }
    if (proto_send_type(fd, ACCEPT) != 0) {
        fclose(file);
        remove(path);
        return;
    }

    /* 0 = saved, REASON_* = tell the sender, -1 = the connection is gone or we cancelled */
    int outcome = receive_chunks(fd, file, filename, transfer_id, size);
    if (outcome == 0)
        outcome = verify_file(fd, file, transfer_id);

    if (fclose(file) != 0) {
        perror("Unable to close destination file");
        if (outcome == 0)
            outcome = errno == ENOSPC ? REASON_DISK_FULL : REASON_INTERNAL;
    }

    if (outcome != 0) {
        /* An unverified or partial file must never stay behind */
        if (remove(path) != 0)
            perror("Unable to remove incomplete file");
        if (outcome > 0)
            error_to_sender(fd, (enum ErrorReason)outcome);
        return;
    }

    printf("[%08" PRIx32 "] SHA-256 verified. File saved to %s\n", transfer_id, path);
    proto_send_type(fd, SUCCESS);
}

/* Lock the prompt, waiting at most timeout_ms. Returns 0, 1 on timeout, or -1 on Ctrl+C. */
static int lock_prompt(long timeout_ms, unsigned cancel_base)
{
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    while (pthread_mutex_trylock(&prompt_lock) != 0) {
        if (util_cancel_count() != cancel_base)
            return -1;
        if (util_elapsed_ms(&start) >= timeout_ms)
            return 1;

        struct timespec pause = { .tv_sec = 0, .tv_nsec = 100 * 1000 * 1000 };
        nanosleep(&pause, NULL);
    }

    return 0;
}

/* The full-screen version of the question: a box with y and n keys */
static enum Answer ask_in_ui(const char *filename, uint64_t size, const char *path,
                             const char *address, const struct timespec *start,
                             unsigned cancel_base)
{
    char size_text[32];
    util_format_bytes((double)size, size_text, sizeof(size_text));
    char body[PATH_BUF_LEN + 512];
    snprintf(body, sizeof(body), "%s wants to send you a file.\n\n  %s  (%s)\n\nSave to: %s",
             address, filename, size_text, path);

    switch (ui_ask("Incoming file", body, TIMEOUT_PROMPT_MS - util_elapsed_ms(start), cancel_base)) {
        case UI_YES: return ANSWER_ACCEPT;
        case UI_NO: return ANSWER_DECLINE;
        case UI_CANCELLED: return ANSWER_CANCELLED;
        default: return ANSWER_TIMEOUT;
    }
}

/* Show the offer and ask whether to accept. The whole wait, including waiting for another
 * offer's prompt to finish, is limited to TIMEOUT_PROMPT_MS. */
static enum Answer ask_user(uint32_t transfer_id, const char *filename, uint64_t size,
                            const char *path, const struct in_addr *sender, unsigned cancel_base)
{
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    int locked = lock_prompt(TIMEOUT_PROMPT_MS, cancel_base);
    if (locked != 0)
        return locked < 0 ? ANSWER_CANCELLED : ANSWER_TIMEOUT;

    char address[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, sender, address, sizeof(address)) == NULL)
        address[0] = '\0';
    printf("\n[%08" PRIx32 "] Incoming file from %s: %s (%" PRIu64 " bytes)\nSave to: %s\n",
           transfer_id, address, filename, size, path);

    enum Answer answer = ANSWER_TIMEOUT;
    if (ui_active()) {
        answer = ask_in_ui(filename, size, path, address, &start, cancel_base);
        pthread_mutex_unlock(&prompt_lock);
        return answer;
    }

    while (true) {
        long remaining = TIMEOUT_PROMPT_MS - util_elapsed_ms(&start);
        if (remaining <= 0)
            break;

        char reply[16];
        int result = input_read_answer("Accept this file? (y/n): ", reply, sizeof(reply),
                                    (int)remaining, cancel_base);
        if (result == INPUT_INTERRUPTED) {
            answer = ANSWER_CANCELLED;
            break;
        }
        if (result == INPUT_TIMEOUT) {
            answer = ANSWER_TIMEOUT;
            break;
        }
        if (result == INPUT_EOF) {
            answer = ANSWER_DECLINE;
            break;
        }
        if (result == INPUT_OK && (strcmp(reply, "y") == 0 || strcmp(reply, "Y") == 0)) {
            answer = ANSWER_ACCEPT;
            break;
        }
        if (result == INPUT_OK && (strcmp(reply, "n") == 0 || strcmp(reply, "N") == 0)) {
            answer = ANSWER_DECLINE;
            break;
        }

        fprintf(stderr, "Enter y to accept or n to decline.\n");
    }

    pthread_mutex_unlock(&prompt_lock);
    return answer;
}

/* Tell the sender we are stopping so it can clean up, then let the CANCEL arrive */
static void cancel_to_sender(int fd, uint32_t transfer_id)
{
    /* Ctrl+C is already counted; the CANCEL itself must still be sent */
    net_set_cancel_base(NO_CANCEL);
    if (proto_send_cancel(fd, transfer_id) == 0)
        net_drain_before_close(fd);
}

/* Drain so unread chunks don't turn the close into a reset that drops the ERROR */
static void error_to_sender(int fd, enum ErrorReason reason)
{
    if (proto_send_error(fd, reason) == 0)
        net_drain_before_close(fd);
}

/* Save CHUNK messages until size bytes arrived.
 * Returns 0, a REASON_* code to send to the sender, or -1 if nothing more can be sent. */
static int receive_chunks(int fd, FILE *file, const char *filename, uint32_t transfer_id,
                          uint64_t size)
{
    struct Progress progress;
    util_progress_start(&progress, "Receiving", filename, transfer_id, size);

    unsigned char buffer[CHUNK_MAX_LEN];
    uint64_t received = 0;
    while (received < size) {
        enum MessageType message;
        int result = proto_recv_type(fd, &message);
        if (result == 0 && message == CANCEL) {
            util_progress_abort(&progress);
            printf("[%08" PRIx32 "] The sender cancelled the transfer.\n", transfer_id);
            return -1;
        }
        if (result == 0 && message != CHUNK) {
            util_progress_abort(&progress);
            fprintf(stderr, "Expected a CHUNK message.\n");
            return REASON_BAD_REQUEST;
        }

        uint32_t chunk_length = 0;
        if (result == 0)
            result = proto_recv_u32(fd, &chunk_length);
        if (result == 0 && (chunk_length == 0 || chunk_length > CHUNK_MAX_LEN ||
                            chunk_length > size - received)) {
            util_progress_abort(&progress);
            fprintf(stderr, "The sender sent an invalid chunk length.\n");
            return REASON_BAD_REQUEST;
        }
        if (result == 0)
            result = net_recv_all(fd, buffer, chunk_length);
        if (result != 0) {
            util_progress_abort(&progress);
            if (result == NET_CANCELLED) {
                printf("[%08" PRIx32 "] Cancelled.\n", transfer_id);
                cancel_to_sender(fd, transfer_id);
            } else {
                fprintf(stderr, "[%08" PRIx32 "] Transfer failed: %s.\n", transfer_id,
                        net_error_text(result));
            }
            return -1;
        }

        if (fwrite(buffer, 1, chunk_length, file) != chunk_length) {
            util_progress_abort(&progress);
            perror("Unable to save received file");
            return errno == ENOSPC ? REASON_DISK_FULL : REASON_INTERNAL;
        }

        received += chunk_length;
        util_progress_update(&progress, received);
    }
    if (size == 0)
        util_progress_update(&progress, 0);

    return 0;
}

/* Check the saved file against the SHA-256 in FINISH. Same return values as receive_chunks. */
static int verify_file(int fd, FILE *file, uint32_t transfer_id)
{
    enum MessageType message;
    int result = proto_recv_type(fd, &message);
    if (result == 0 && message == CANCEL) {
        printf("[%08" PRIx32 "] The sender cancelled the transfer.\n", transfer_id);
        return -1;
    }
    if (result == 0 && message != FINISH) {
        fprintf(stderr, "Expected a FINISH message after the file.\n");
        return REASON_BAD_REQUEST;
    }

    unsigned char expected[SHA256_LEN];
    if (result == 0)
        result = net_recv_all(fd, expected, sizeof(expected));
    if (result != 0) {
        fprintf(stderr, "[%08" PRIx32 "] Transfer failed: %s.\n", transfer_id,
                net_error_text(result));
        return -1;
    }

    /* Flush saved bytes before reading the file back */
    if (fflush(file) != 0) {
        int error = errno;
        perror("Unable to flush received file");
        return error == ENOSPC ? REASON_DISK_FULL : REASON_INTERNAL;
    }

    unsigned char actual[SHA256_LEN];
    if (hash_file(file, actual) < 0)
        return REASON_INTERNAL;

    if (memcmp(expected, actual, SHA256_LEN) != 0) {
        fprintf(stderr, "[%08" PRIx32 "] SHA-256 checksum mismatch.\n", transfer_id);
        return REASON_HASH_MISMATCH;
    }

    return 0;
}
