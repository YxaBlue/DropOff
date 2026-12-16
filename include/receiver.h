#ifndef DROPOFF_RECEIVER_H
#define DROPOFF_RECEIVER_H

#include "proto.h"

/* Listen for senders, announce this device to discovery requests, and handle each incoming
 * transfer in its own thread. Received files go to ~/DropOff. Runs until Ctrl+C is pressed
 * while no transfer is active (Ctrl+C during a transfer cancels that transfer instead).
 * Returns 0, or -1 if it could not start listening. */
int receiver_run(const struct Peer *self);

#endif /* DROPOFF_RECEIVER_H */
