#ifndef DROPOFF_INPUT_H
#define DROPOFF_INPUT_H

#include "util.h"

#include <stddef.h>

/* Results of input_read_line and input_read_answer (0 is success, negative is failure) */
#define INPUT_OK 0
#define INPUT_EOF (-1)              /* End of input or a read error */
#define INPUT_TOO_LONG (-2)         /* Line did not fit; the rest was discarded */
#define INPUT_TIMEOUT (-3)
#define INPUT_INTERRUPTED (-4)      /* Ctrl+C arrived while waiting */

/* Read one line typed by the user. A background thread owns stdin and gives each line to
 * one caller, so several threads can wait for input safely.
 * timeout_ms < 0 waits forever. cancel_base is compared with util_cancel_count(). */
int input_read_line(const char *prompt, char *line, size_t capacity, int timeout_ms,
                    unsigned cancel_base);

/* Like input_read_line, for a question about an incoming file. It gets the next line before
 * any input_read_line call (the menu), and ignores text typed before it was asked. */
int input_read_answer(const char *prompt, char *line, size_t capacity, int timeout_ms,
                      unsigned cancel_base);

#endif /* DROPOFF_INPUT_H */
