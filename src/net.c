#include "net.h"
#include "proto.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define POLL_SLICE_MS 200   /* How often a blocked call looks for Ctrl+C */

static _Thread_local int thread_timeout_ms = NET_DEFAULT_TIMEOUT_MS;
static _Thread_local unsigned thread_cancel_base = NO_CANCEL;

void net_set_timeout(int timeout_ms)
{
    thread_timeout_ms = timeout_ms;
}

void net_set_cancel_base(unsigned cancel_base)
{
    thread_cancel_base = cancel_base;
}

static bool cancelled(void)
{
    return thread_cancel_base != NO_CANCEL && util_cancel_count() != thread_cancel_base;
}

/* Wait until the socket is ready for the given poll events.
 * Returns 0 when ready, or a negative code. */
static int wait_for(int fd, short events, const struct timespec *start, int timeout_ms,
                    bool can_cancel)
{
    while (true) {
        if (can_cancel && cancelled())
            return NET_CANCELLED;

        long remaining = timeout_ms - util_elapsed_ms(start);
        if (remaining <= 0)
            return NET_TIMEOUT;

        struct pollfd waiting = { .fd = fd, .events = events };
        int slice = remaining < POLL_SLICE_MS ? (int)remaining : POLL_SLICE_MS;
        int ready = poll(&waiting, 1, slice);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            return NET_ERR;
        }
        if (ready > 0)
            return 0;
    }
}

int net_send_all(int fd, const void *data, size_t length)
{
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    const unsigned char *bytes = data;
    size_t offset = 0;
    while (offset < length) {
        /* Once a message has started, finish it: a half-sent CHUNK followed by CANCEL
         * would be read as chunk data */
        int result = wait_for(fd, POLLOUT, &start, thread_timeout_ms, offset == 0);
        if (result != 0)
            return result;

        /* MSG_NOSIGNAL: a closed peer gives EPIPE here instead of killing the program */
        ssize_t sent = send(fd, bytes + offset, length - offset, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            if (errno == EPIPE || errno == ECONNRESET)
                return NET_CLOSED;
            return NET_ERR;
        }

        offset += (size_t)sent;
    }

    return 0;
}

int net_recv_all(int fd, void *data, size_t length)
{
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    unsigned char *bytes = data;
    size_t offset = 0;
    while (offset < length) {
        int result = wait_for(fd, POLLIN, &start, thread_timeout_ms, true);
        if (result != 0)
            return result;

        ssize_t count = recv(fd, bytes + offset, length - offset, MSG_DONTWAIT);
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            if (errno == ECONNRESET)
                return NET_CLOSED;
            return NET_ERR;
        }
        if (count == 0)
            return NET_CLOSED;

        offset += (size_t)count;
    }

    return 0;
}

int net_recv_line(int fd, char *line, size_t capacity)
{
    /* One byte at a time so nothing from the next message is consumed */
    size_t length = 0;
    while (true) {
        char character;
        int result = net_recv_all(fd, &character, 1);
        if (result != 0)
            return result;

        if (character == '\n') {
            line[length] = '\0';
            return 0;
        }
        if (character == '\0')
            return NET_BAD_DATA;

        /* The buffer holds capacity - 1 characters plus the terminator; more is too long */
        if (length + 1 >= capacity)
            return NET_BAD_DATA;
        line[length++] = character;
    }
}

int net_has_data(int fd)
{
    struct pollfd waiting = { .fd = fd, .events = POLLIN };
    int ready;
    do {
        ready = poll(&waiting, 1, 0);
    } while (ready < 0 && errno == EINTR);

    return ready < 0 ? NET_ERR : ready > 0;
}

int net_connect(const struct in_addr *address, uint16_t port, int timeout_ms)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return NET_ERR;

    /* Connect without blocking so an unreachable address cannot hang the program */
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return NET_ERR;
    }

    struct sockaddr_in target = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr = *address
    };
    if (connect(fd, (struct sockaddr *)&target, sizeof(target)) < 0) {
        if (errno != EINPROGRESS) {
            close(fd);
            return NET_ERR;
        }

        struct timespec start;
        clock_gettime(CLOCK_MONOTONIC, &start);
        int result = wait_for(fd, POLLOUT, &start, timeout_ms, true);
        if (result != 0) {
            close(fd);
            return result;
        }

        /* The outcome of the connection attempt is stored in SO_ERROR */
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0 || error != 0) {
            if (error != 0)
                fprintf(stderr, "Unable to connect: %s\n", strerror(error));
            close(fd);
            return NET_ERR;
        }
    }

    /* The rest of the program uses poll() with MSG_DONTWAIT, so non-blocking mode is fine */
    return fd;
}

void net_drain_before_close(int fd)
{
    shutdown(fd, SHUT_WR);

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    char scratch[512];
    while (util_elapsed_ms(&start) < CANCEL_DRAIN_MS) {
        struct pollfd waiting = { .fd = fd, .events = POLLIN };
        int ready = poll(&waiting, 1, 100);
        if (ready < 0 && errno != EINTR)
            return;
        if (ready > 0) {
            ssize_t count = recv(fd, scratch, sizeof(scratch), MSG_DONTWAIT);
            /* 0 means the peer closed too; errors other than "try again" end the wait */
            if (count == 0 || (count < 0 && errno != EINTR && errno != EAGAIN))
                return;
        }
    }
}

const char *net_error_text(int code)
{
    switch (code) {
        case NET_TIMEOUT:
            return "timed out";
        case NET_CANCELLED:
            return "cancelled";
        case NET_CLOSED:
            return "the other device closed the connection";
        case NET_BAD_DATA:
            return "the other device sent an invalid message";
        default:
            return errno != 0 ? strerror(errno) : "network error";
    }
}
