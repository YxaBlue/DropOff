#ifndef DROPOFF_CLI_H
#define DROPOFF_CLI_H

#include "proto.h"

/* Show the main menu and run the chosen action until the user exits.
 * Returns 0 on a normal exit, or -1 if input failed. */
int cli_run(const struct Peer *self);

/* Parse "<ip> [port]" into a target; prints the reason when it is not valid.
 * Returns 0, or -1. */
int cli_parse_target(char *text, struct Peer *target);

#endif /* DROPOFF_CLI_H */
