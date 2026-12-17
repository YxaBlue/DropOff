#ifndef DROPOFF_DISCOVERY_H
#define DROPOFF_DISCOVERY_H

#include "proto.h"

/* Broadcast DISCOVER and collect ANNOUNCE replies for about 2 seconds, one entry per device.
 * This device itself is left out. Returns the number of devices found, or -1 on error. */
int discovery_find(struct Peer *peers, int capacity);

/* Search again for a paired device by its device ID, because its address may have changed.
 * Returns 0 and fills in found, or -1 if the device did not answer. */
int discovery_rediscover(const struct Peer *paired, struct Peer *found);

/* Answer DISCOVER with ANNOUNCE in a background thread while this device can receive.
 * discovery_responder_start returns 0, or -1 on error. */
int discovery_responder_start(const struct Peer *self);
void discovery_responder_stop(void);

#endif /* DROPOFF_DISCOVERY_H */
