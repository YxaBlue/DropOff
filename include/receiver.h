#ifndef DROPOFF_RECEIVER_H
#define DROPOFF_RECEIVER_H

#include "proto.h"

/* Listen, answer discovery and handle transfers in background threads. Files go to ~/DropOff.
 * Returns 0, or -1 if the port is unavailable. */
int receiver_start(const struct Peer *self);

/* Stop listening and wait for running transfers */
void receiver_stop(void);

/* Wait for files until Ctrl+C with no transfer running. Returns -1 if receiving can't start. */
int receiver_wait(const struct Peer *self);

#endif /* DROPOFF_RECEIVER_H */
