#include "term.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#define ESC_WAIT_MS 30      /* A lone Esc vs the start of an arrow key */

static int out_fd = -1;
static struct termios saved;

int term_open(int fd)
{
    if (tcgetattr(STDIN_FILENO, &saved) < 0)
        return -1;

    /* No echo, no line editing, and Ctrl+C arrives as a key instead of SIGINT */
    struct termios raw = saved;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) < 0)
        return -1;

    out_fd = fd;
    const char *enter = "\033[?1049h\033[?25l\033[H\033[2J";   /* alternate screen, hide cursor */
    term_write(enter, strlen(enter));
    return 0;
}

void term_close(void)
{
    if (out_fd < 0)
        return;
    const char *leave = "\033[0m\033[?25h\033[?1049l";
    term_write(leave, strlen(leave));
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
    out_fd = -1;
}

bool term_size(int *lines, int *columns)
{
    struct winsize size;
    if (out_fd < 0 || ioctl(out_fd, TIOCGWINSZ, &size) < 0 || size.ws_row == 0)
        return false;
    *lines = size.ws_row;
    *columns = size.ws_col;
    return true;
}

void term_write(const char *text, size_t length)
{
    while (length > 0 && out_fd >= 0) {
        ssize_t written = write(out_fd, text, length);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            break;
        text += written;
        length -= (size_t)written;
    }
}

/* Returns a byte, KEY_NONE when nothing arrives in time, or KEY_EOF */
static int read_byte(int timeout_ms)
{
    struct pollfd waiting = { .fd = STDIN_FILENO, .events = POLLIN };
    int ready = poll(&waiting, 1, timeout_ms);
    if (ready < 0)
        return errno == EINTR ? KEY_NONE : KEY_EOF;
    if (ready == 0)
        return KEY_NONE;

    unsigned char byte;
    ssize_t count = read(STDIN_FILENO, &byte, 1);
    if (count < 0)
        return errno == EINTR || errno == EAGAIN ? KEY_NONE : KEY_EOF;
    return count == 0 ? KEY_EOF : byte;
}

/* After "Esc [" or "Esc O": arrows, Home/End, Delete, Page Up/Down */
static int read_sequence(void)
{
    char text[8];
    size_t length = 0;
    while (length < sizeof(text) - 1) {
        int byte = read_byte(ESC_WAIT_MS);
        if (byte < 0)
            return KEY_ESC;
        text[length++] = (char)byte;
        if (byte >= 0x40 && byte <= 0x7e)
            break;      /* final byte of the sequence */
    }
    text[length] = '\0';

    switch (text[length - 1]) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT;
        case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        case '~': break;
        default: return KEY_NONE;
    }
    switch (text[0]) {
        case '1': case '7': return KEY_HOME;
        case '4': case '8': return KEY_END;
        case '3': return KEY_DELETE;
        case '5': return KEY_PAGE_UP;
        case '6': return KEY_PAGE_DOWN;
        default: return KEY_NONE;
    }
}

int term_read_key(int timeout_ms)
{
    int byte = read_byte(timeout_ms);
    switch (byte) {
        case KEY_NONE:
        case KEY_EOF:
            return byte;
        case '\r':
        case '\n':
            return KEY_ENTER;
        case 0x7f:
        case 0x08:
            return KEY_BACKSPACE;
        case '\t':
            return KEY_TAB;
        case 0x03:
            return KEY_CTRL_C;
        case 0x15:
            return KEY_CTRL_U;
        case 0x1b: {
            int next = read_byte(ESC_WAIT_MS);
            if (next == '[' || next == 'O')
                return read_sequence();
            return KEY_ESC;     /* a lone Esc, or Alt+key */
        }
        default:
            return byte < 0x20 ? KEY_NONE : byte;
    }
}
