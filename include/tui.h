#ifndef DROPOFF_TUI_H
#define DROPOFF_TUI_H

#include "proto.h"

/* The full-screen menus, used instead of cli_run once ui_start succeeded.
 * Returns 0 when the user quits. */
int tui_run(const struct Peer *self);

#endif /* DROPOFF_TUI_H */
