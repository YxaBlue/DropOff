#ifndef DROPOFF_PEERS_H
#define DROPOFF_PEERS_H

#include "proto.h"

/* Load this device's nickname and device ID from ~/.dropoff/self.conf, creating them on first
 * run. A non-NULL requested_name replaces the stored nickname. Returns 0, or -1 on error. */
int peers_load_self(const char *requested_name, struct Peer *self);

/* Read the address book (~/.dropoff/peers.conf). Returns the number of peers, or -1 on error. */
int peers_load(struct Peer *list, int capacity);

/* Save a paired device, replacing an entry with the same device ID. Returns 0, or -1. */
int peers_add(const struct Peer *peer);

/* Remove the paired device with this device ID. Returns 0, or -1 if it was not found. */
int peers_remove(const unsigned char device_id[DEVICE_ID_LEN]);

#endif /* DROPOFF_PEERS_H */
