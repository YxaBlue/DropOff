#ifndef DROPOFF_UI_H
#define DROPOFF_UI_H


/* A panel fixed at the bottom of the terminal that shows live transfers.
 * It is only used when stdout is a terminal; otherwise every function does nothing. */

void ui_start(const char *nickname);
void ui_stop(void);
void ui_refresh(void);

/* Returns a panel row for the transfer, or -1 when the panel is off or full */
int ui_transfer_begin(const char *label, const char *name);
void ui_transfer_update(int row, int percent, const char *detail);
void ui_transfer_end(int row);

#endif
