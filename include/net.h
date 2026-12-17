#ifndef DROPOFF_NET_H
#define DROPOFF_NET_H

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>

/* Every function here returns 0 on success (or a count or file descriptor where noted)
 * and a negative code on failure. */
#define NET_ERR (-1)            /* Socket error */
#define NET_TIMEOUT (-2)        /* The step took longer than the timeout */
#define NET_CANCELLED (-3)      /* Ctrl+C arrived while waiting */
#define NET_CLOSED (-4)         /* The peer closed the connection */
#define NET_BAD_DATA (-5)       /* The peer sent something that breaks the protocol */

#define NET_DEFAULT_TIMEOUT_MS 15000

/* Per-thread limits used by every send and receive call below.
 * The timeout covers one call; the cancel base is compared with util_cancel_count(). */
void net_set_timeout(int timeout_ms);
void net_set_cancel_base(unsigned cancel_base);

/* Send or receive exactly this many bytes, even when the socket moves them in pieces */
int net_send_all(int fd, const void *data, size_t length);
int net_recv_all(int fd, void *data, size_t length);

/* Read one line without consuming bytes of the next message (the "\n" is not stored).
 * capacity includes the terminator, so at most capacity - 1 characters are accepted. */
int net_recv_line(int fd, char *line, size_t capacity);

/* 1 if bytes (or a close) are waiting to be read, 0 if not, negative on error */
int net_has_data(int fd);

/* Connect with a timeout; returns the socket or a negative code */
int net_connect(const struct in_addr *address, uint16_t port, int timeout_ms);

/* After sending CANCEL or ERROR: half-close and discard incoming bytes for a short time, so
 * the message is not lost to a TCP reset. The caller still closes the socket. */
void net_drain_before_close(int fd);

/* Describe a negative code for the user */
const char *net_error_text(int code);

#endif /* DROPOFF_NET_H */
