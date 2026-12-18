#ifndef DROPOFF_TERM_H
#define DROPOFF_TERM_H

/* Low-level terminal access for the full-screen interface: raw keys, screen size, output */

#include <stdbool.h>
#include <stddef.h>

/* term_read_key results besides plain bytes (printable ASCII and UTF-8 bytes) */
enum Key {
    KEY_NONE = -1,          /* Timed out */
    KEY_EOF = -2,           /* The terminal is gone */
    KEY_ENTER = 1000,
    KEY_ESC,
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_BACKSPACE,
    KEY_DELETE,
    KEY_TAB,
    KEY_CTRL_C,
    KEY_CTRL_U
};

/* Switch to raw keys and the alternate screen. Output goes to fd, a copy of the terminal. */
int term_open(int fd);
void term_close(void);
bool term_size(int *lines, int *columns);
int term_read_key(int timeout_ms);
void term_write(const char *text, size_t length);

#endif /* DROPOFF_TERM_H */
