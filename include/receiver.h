#ifndef DROPOFF_RECEIVER_H
#define DROPOFF_RECEIVER_H

#include "proto.h"

/* Start receiving in the background: listen for senders, answer discovery requests, and
 * handle each incoming transfer in its own thread, asking the user to accept each offer.
 * Received files go to ~/DropOff. Returns 0 (also if already running), or -1 if the port
 * could not be opened, for example because another DropOff on this machine uses it. */
int receiver_start(const struct Peer *self);

/* Stop listening and answering discovery, then wait for running transfers to finish. */
void receiver_stop(void);

/* Receive mode in the foreground: wait for files until Ctrl+C is pressed while no transfer
 * is active (Ctrl+C during a transfer cancels it instead). Starts receiving if needed.
 * Returns 0, or -1 if receiving could not start. */
int receiver_wait(const struct Peer *self);

#endif /* DROPOFF_RECEIVER_H */
