#ifndef DROPOFF_SENDER_H
#define DROPOFF_SENDER_H

#include "proto.h"

#include <stddef.h>

#define SENDER_UNREACHABLE (-2)     /* Could not connect; later files would fail too */

/* Send a file to a device. If the target is a paired device and connecting fails, search for it
 * again by device ID, update the address book, and retry once. The target is updated in place
 * when its address changed. Ctrl+C cancels the transfer. Returns 0 only if the receiver
 * confirmed the SHA-256 checksum, SENDER_UNREACHABLE if it could not connect, otherwise -1. */
int sender_send_file(struct Peer *target, bool paired, const char *path);

/* Send each file as its own transfer. A declined or failed file does not stop the rest;
 * Ctrl+C or an unreachable device does. Returns 0 only if every file was verified. */
int sender_send_files(struct Peer *target, bool paired, char *const *paths, size_t count);

/* Tell a discovered device we are pairing, then save it once it acknowledges.
 * Returns 0, or -1 with the reason printed. */
int sender_pair(const struct Peer *self, const struct Peer *peer);

#endif /* DROPOFF_SENDER_H */
