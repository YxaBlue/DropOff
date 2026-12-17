#include "ui.h"

#include "proto.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define UI_ROWS 4                   /* Transfers shown at once */
#define UI_HEIGHT (UI_ROWS + 1)     /* Plus the title bar */
#define UI_MIN_LINES 12             /* Smaller terminals keep the plain output */
#define UI_MIN_COLUMNS 50
#define UI_LINE_LEN 512
#define BAR_WIDTH 20

struct Row {
    bool used;
    char label[16];
    char name[64];
    int percent;
    char detail[96];
};

/* The lock covers all panel state and every panel write */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool active;
static int lines;
static int columns;
static char title[UI_LINE_LEN];
static struct Row rows[UI_ROWS];

static bool read_size(int *new_lines, int *new_columns)
{
    struct winsize size;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) < 0)
        return false;
    *new_lines = size.ws_row;
    *new_columns = size.ws_col;
    return *new_lines >= UI_MIN_LINES && *new_columns >= UI_MIN_COLUMNS;
}

static void append(char *out, size_t capacity, size_t *used, const char *format, ...)
    __attribute__((format(printf, 4, 5)));

static void append(char *out, size_t capacity, size_t *used, const char *format, ...)
{
    if (*used >= capacity)
        return;
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(out + *used, capacity - *used, format, arguments);
    va_end(arguments);
    if (length > 0)
        *used += (size_t)length < capacity - *used ? (size_t)length : capacity - *used - 1;
}

/* Write everything in one call so other threads' output can't land inside it */
static void write_terminal(const char *text, size_t length)
{
    flockfile(stdout);
    fflush(stdout);
    while (length > 0) {
        ssize_t written = write(STDOUT_FILENO, text, length);
        if (written <= 0)
            break;
        text += written;
        length -= (size_t)written;
    }
    funlockfile(stdout);
}

/* Lines above the panel scroll; the panel stays put */
static void set_scroll_region(char *out, size_t capacity, size_t *used)
{
    append(out, capacity, used, "\033[1;%dr", lines - UI_HEIGHT);
}

static void format_row(const struct Row *row, char *text, size_t capacity)
{
    char bar[BAR_WIDTH + 1];
    int filled = row->percent * BAR_WIDTH / 100;
    for (int i = 0; i < BAR_WIDTH; i++)
        bar[i] = i < filled ? '#' : '-';
    bar[BAR_WIDTH] = '\0';
    snprintf(text, capacity, " %-9s %-24.24s [%s] %3d%%  %s", row->label, row->name, bar,
             row->percent, row->detail);
}

static void draw_locked(void)
{
    char out[8192];
    size_t used = 0;

    /* Follow terminal resizes; a too-small terminal just stops redrawing */
    int new_lines;
    int new_columns;
    if (!read_size(&new_lines, &new_columns))
        return;
    append(out, sizeof(out), &used, "\0337");  /* save the cursor */
    if (new_lines != lines || new_columns != columns) {
        lines = new_lines;
        columns = new_columns;
        set_scroll_region(out, sizeof(out), &used);
    }

    bool any = false;
    for (int i = 0; i < UI_ROWS; i++)
        any = any || rows[i].used;

    int width = columns - 1;   /* never touch the last column, so nothing wraps */
    for (int i = 0; i < UI_HEIGHT; i++) {
        char text[UI_LINE_LEN];
        if (i == 0)
            snprintf(text, sizeof(text), "%s", title);
        else if (rows[i - 1].used)
            format_row(&rows[i - 1], text, sizeof(text));
        else if (i == 1 && !any)
            snprintf(text, sizeof(text), " No transfers right now.");
        else
            text[0] = '\0';

        append(out, sizeof(out), &used, "\033[%d;1H\033[2K", lines - UI_HEIGHT + 1 + i);
        if (i == 0)
            append(out, sizeof(out), &used, "\033[7m%-*.*s\033[0m", width, width, text);
        else
            append(out, sizeof(out), &used, "%.*s", width, text);
    }
    append(out, sizeof(out), &used, "\0338");  /* back to where the user was */
    write_terminal(out, used);
}

void ui_start(const char *nickname)
{
    const char *term = getenv("TERM");
    if (!isatty(STDOUT_FILENO) || term == NULL || strcmp(term, "dumb") == 0)
        return;

    pthread_mutex_lock(&lock);
    if (!active && read_size(&lines, &columns)) {
        snprintf(title, sizeof(title),
                 " DropOff  |  %s  |  receiving on port %d  |  Ctrl+C cancels transfers",
                 nickname, DROPOFF_PORT);
        char out[256];
        size_t used = 0;
        append(out, sizeof(out), &used, "\033[2J");
        set_scroll_region(out, sizeof(out), &used);
        append(out, sizeof(out), &used, "\033[1;1H");
        write_terminal(out, used);
        active = true;
        atexit(ui_stop);
        draw_locked();
    }
    pthread_mutex_unlock(&lock);
}

void ui_stop(void)
{
    pthread_mutex_lock(&lock);
    if (active) {
        active = false;
        char out[512];
        size_t used = 0;
        append(out, sizeof(out), &used, "\033[r");   /* whole screen scrolls again */
        for (int i = 0; i < UI_HEIGHT; i++)
            append(out, sizeof(out), &used, "\033[%d;1H\033[2K", lines - UI_HEIGHT + 1 + i);
        append(out, sizeof(out), &used, "\033[%d;1H", lines - UI_HEIGHT + 1);
        write_terminal(out, used);
    }
    pthread_mutex_unlock(&lock);
}

void ui_refresh(void)
{
    pthread_mutex_lock(&lock);
    if (active)
        draw_locked();
    pthread_mutex_unlock(&lock);
}

int ui_transfer_begin(const char *label, const char *name)
{
    int found = -1;
    pthread_mutex_lock(&lock);
    for (int i = 0; active && i < UI_ROWS && found < 0; i++) {
        if (!rows[i].used) {
            found = i;
            rows[i] = (struct Row){ .used = true };
            snprintf(rows[i].label, sizeof(rows[i].label), "%s", label);
            snprintf(rows[i].name, sizeof(rows[i].name), "%s", name);
            draw_locked();
        }
    }
    pthread_mutex_unlock(&lock);
    return found;
}

void ui_transfer_update(int row, int percent, const char *detail)
{
    if (row < 0 || row >= UI_ROWS)
        return;
    pthread_mutex_lock(&lock);
    rows[row].percent = percent;
    snprintf(rows[row].detail, sizeof(rows[row].detail), "%s", detail);
    if (active)
        draw_locked();
    pthread_mutex_unlock(&lock);
}

void ui_transfer_end(int row)
{
    if (row < 0 || row >= UI_ROWS)
        return;
    pthread_mutex_lock(&lock);
    rows[row].used = false;
    if (active)
        draw_locked();
    pthread_mutex_unlock(&lock);
}
