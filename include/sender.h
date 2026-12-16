#ifndef DROPOFF_SENDER_H
#define DROPOFF_SENDER_H

#include "proto.h"

/* Send a file to a device. If the target is a paired device and connecting fails, search for it
 * again by device ID, update the address book, and retry once. The target is updated in place
 * when its address changed. Ctrl+C cancels the transfer. Returns 0 only if the receiver
 * confirmed the SHA-256 checksum, otherwise -1. */
int sender_send_file(struct Peer *target, bool paired, const char *path);

#endif /* DROPOFF_SENDER_H */
