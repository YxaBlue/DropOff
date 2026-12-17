#ifndef DROPOFF_INPUT_H
#define DROPOFF_INPUT_H

#include "util.h"

#include <stddef.h>

/* Results of input_read_line and input_read_answer */
#define INPUT_OK 0
#define INPUT_EOF (-1)              /* End of input or a read error */
#define INPUT_TOO_LONG (-2)         /* Line did not fit; the rest was discarded */
#define INPUT_TIMEOUT (-3)
#define INPUT_INTERRUPTED (-4)      /* Ctrl+C arrived while waiting */

/* Read one line from stdin; safe from several threads. timeout_ms < 0 waits forever. */
int input_read_line(const char *prompt, char *line, size_t capacity, int timeout_ms,
                    unsigned cancel_base);

/* Like input_read_line, but gets the next line before the menu (incoming-file prompts) */
int input_read_answer(const char *prompt, char *line, size_t capacity, int timeout_ms,
                      unsigned cancel_base);

#endif /* DROPOFF_INPUT_H */
