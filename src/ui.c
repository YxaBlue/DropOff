#include "ui.h"

#include "term.h"
#include "util.h"

#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MIN_LINES 16
#define MIN_COLUMNS 60
#define MAX_ROWS 4              /* Transfers shown at once */
#define MAX_ITEMS 64
#define ITEM_LEN 160
#define NOTE_LEN 1024
#define FIELD_LEN 4096
#define LOG_CAPACITY 300
#define LOG_LINE_LEN 400
#define KEY_QUEUE_LEN 64
#define KEY_POLL_MS 150         /* Also how often a resize is noticed and the pulse moves */
#define PULSE_MS 300            /* One step of the "listening" pulse */
#define SPLASH_STEP_MS 70       /* The parachute falls one row per step */
#define SPLASH_HOLD_MS 700
#define SPLASH_SPLIT 20         /* Columns of the parachute; the name sits to the right */
#define ASK_REDRAW_MS 250       /* Countdown refresh */

enum Mode { MODE_MENU, MODE_TEXT, MODE_BUSY };

struct Row {
    bool used;
    char label[16];
    char name[64];
    int percent;
    char detail[128];
};

struct LogLine {
    bool error;
    char text[LOG_LINE_LEN];
};

/* What the main thread is showing; copied so any thread can redraw it */
struct View {
    enum Mode mode;
    char title[128];
    char note[NOTE_LEN];
    char items[MAX_ITEMS][ITEM_LEN];
    int count;
    int selected;
    int top;                    /* First item shown when the list scrolls */
    char hints[192];
    char label[128];
    char field[FIELD_LEN];
    size_t cursor;
    bool logo;                  /* Draw LOGO beside the menu */
    const char *confirm;        /* A yes/no question from the main thread, or NULL */
    char confirm_title[128];
};

/* A question from a receiver thread, drawn over everything else */
struct Ask {
    bool active;
    int answer;                 /* An enum UiAnswer, or -1 while waiting */
    char title[128];
    char body[NOTE_LEN];
    struct timespec start;
    long timeout_ms;
};

/* The lock covers everything below and every write to the terminal */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static bool active;
static atomic_bool stopping;
static bool clear_next;
static int tty_fd = -1;
static int saved_err = -1;
static pthread_t key_thread;
static pthread_t log_thread;
static int out_pipe[2] = { -1, -1 };
static int err_pipe[2] = { -1, -1 };

static char nickname_text[64];
static char status_text[128];
static bool listening;          /* Receiving runs, so the pulse moves */
static int pulse_shown = -1;
static struct timespec pulse_start;

/* Startup splash: a file floats down on a parachute next to the name */
static const char *const SPLASH[] = {
    "      ▄▄▄▄▄▄▄▄▄",
    "   ▄█████████████▄",
    "  ▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀",
    "   ╲      │      ╱    █▀▀▀▄                ▄▀▀▀▄  ▄▀▀  ▄▀▀",
    "    ╲     │     ╱     █   █ █▄▀▀ ▄▀▀▄ █▀▀▄ █   █ ▀█▀▀ ▀█▀▀",
    "     ╲    │    ╱      █▄▄▄▀ █    ▀▄▄▀ █▄▄▀ ▀▄▄▄▀  █    █",
    "      ╲   │   ╱                       █",
    "       ╲┌─┴─╮╱",
    "        │ ══╰╮        peer-to-peer file drops",
    "        │ ═══│        over your local network",
    "        └────┘",
};
#define SPLASH_LINES 11
#define SPLASH_WIDTH 58

/* Beside the main menu */
static const char *const LOGO[] = {
    "     ┌──╮",
    "     │ ═╰╮",
    "     └───┘",
    "┌───╮     ╭───┐",
    "└───┴─────┴───┘",
};
#define LOGO_LINES 5
#define LOGO_WIDTH 15

/* In the empty Transfers line while receiving */
static const char *const PULSE[] = { "   ·   ", "  (·)  ", " ((·)) ", "(((·)))" };

/* In the incoming-file box */
static const char *const FILE_ICON[] = { "┌─╮", "│≡╰╮", "└──┘" };
#define ICON_WIDTH 6            /* Icon plus a gap before the text */
static struct Row rows[MAX_ROWS];
static struct View view;
static struct Ask ask;

static struct LogLine log_lines[LOG_CAPACITY];
static unsigned log_count;
static char partial[2][LOG_LINE_LEN];
static size_t partial_len[2];

static int keys[KEY_QUEUE_LEN];
static int key_head;
static int key_count;
static bool drop_keys;
static bool keys_closed;     /* The terminal is gone; every read is KEY_EOF */

static char *frame;
static size_t frame_len;
static size_t frame_cap;

/* ---- Building a frame ---- */

static void put(const char *text, size_t length)
{
    if (frame_len + length + 1 > frame_cap) {
        size_t capacity = (frame_len + length + 1) * 2;
        char *bigger = realloc(frame, capacity);
        if (bigger == NULL)
            return;
        frame = bigger;
        frame_cap = capacity;
    }
    memcpy(frame + frame_len, text, length);
    frame_len += length;
}

static void putf(const char *format, ...) __attribute__((format(printf, 1, 2)));

static void putf(const char *format, ...)
{
    char text[512];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    if (length > 0)
        put(text, (size_t)length < sizeof(text) ? (size_t)length : sizeof(text) - 1);
}

/* Columns in UTF-8 text, counting one per character */
static int text_columns(const char *text, size_t length)
{
    int columns = 0;
    for (size_t i = 0; i < length; i++) {
        if (((unsigned char)text[i] & 0xc0) != 0x80)
            columns++;
    }
    return columns;
}

/* Bytes that make up the first columns characters of text, reading at most length bytes */
static size_t bytes_for_columns_n(const char *text, size_t length, int columns)
{
    size_t i = 0;
    int seen = 0;
    while (i < length && text[i] != '\0') {
        if (((unsigned char)text[i] & 0xc0) != 0x80) {
            if (seen == columns)
                break;
            seen++;
        }
        i++;
    }
    return i;
}

static size_t bytes_for_columns(const char *text, int columns)
{
    return bytes_for_columns_n(text, strlen(text), columns);
}

/* Write the first length bytes of text, cut or padded to exactly width columns */
static void put_fit_n(const char *text, size_t length, int width)
{
    length = bytes_for_columns_n(text, length, width);
    put(text, length);
    for (int i = text_columns(text, length); i < width; i++)
        put(" ", 1);
}

static void put_fit(const char *text, int width)
{
    put_fit_n(text, strlen(text), width);
}

static void put_line(int row, int width, const char *style, const char *text)
{
    putf("\033[%d;1H\033[0m%s", row, style);
    put_fit(text, width);
    put("\033[0m", 4);
}

static void put_rule(int row, int width, const char *label)
{
    putf("\033[%d;1H\033[0;2m\u2500\u2500 \033[0;1m%s\033[0;2m ", row, label);
    for (int i = text_columns(label, strlen(label)) + 4; i < width; i++)
        put("\u2500", strlen("\u2500"));
    put("\033[0m", 4);
}

/* Split text into lines of at most width columns: at newlines, and at the last space
 * that fits when a line is too long. Returns the number of lines, up to max. */
static int wrap_text(const char *text, int width, const char **starts, size_t *lengths, int max)
{
    int count = 0;
    while (*text != '\0' && count < max) {
        size_t remaining = strcspn(text, "\n");
        const char *part = text;
        do {
            size_t take = bytes_for_columns_n(part, remaining, width);
            if (take < remaining) {
                size_t space = take;
                while (space > 0 && part[space] != ' ')
                    space--;
                if (space > 0)
                    take = space;
            }
            starts[count] = part;
            lengths[count] = take;
            count++;
            part += take;
            remaining -= take;
            while (remaining > 0 && *part == ' ') {
                part++;
                remaining--;
            }
        } while (remaining > 0 && count < max);
        text = part + remaining;
        if (*text == '\n')
            text++;
    }
    return count;
}

/* ---- Drawing ---- */

static void draw_header(int columns)
{
    char left[160];
    snprintf(left, sizeof(left), " DropOff  \u00b7  %s", nickname_text);
    int left_columns = text_columns(left, strlen(left));
    int right_columns = text_columns(status_text, strlen(status_text)) + 1;
    char line[512];
    if (left_columns + right_columns + 2 <= columns)
        snprintf(line, sizeof(line), "%s%*s%s ", left, columns - left_columns - right_columns, "",
                 status_text);
    else
        snprintf(line, sizeof(line), "%s", left);
    put_line(1, columns, "\033[1;7m", line);
}

static void format_row(const struct Row *row, int columns, char *text, size_t capacity)
{
    /* Narrow terminals get a shorter name and bar so the speed and time left still fit */
    bool wide = columns >= 100;
    int bar_width = wide ? 24 : 10;
    char bar[24 * 3 + 1];
    size_t used = 0;
    int filled = row->percent * bar_width / 100;
    for (int i = 0; i < bar_width; i++) {
        const char *cell = i < filled ? "\u2588" : "\u2591";
        memcpy(bar + used, cell, 3);
        used += 3;
    }
    bar[used] = '\0';
    snprintf(text, capacity, " %-9s %-*.*s %s%4d%% %s", row->label, wide ? 22 : 10,
             wide ? 22 : 10, row->name, bar, row->percent, row->detail);
}

static void draw_log(int first_row, int count, int columns)
{
    int width = columns - 2;
    int row = first_row + count - 1;
    unsigned shown = 0;
    /* Newest at the bottom */
    while (row >= first_row && shown < log_count && shown < LOG_CAPACITY) {
        const struct LogLine *entry = &log_lines[(log_count - 1 - shown) % LOG_CAPACITY];
        const char *starts[8];
        size_t lengths[8];
        int parts = wrap_text(entry->text, width, starts, lengths, 8);
        for (int part = parts - 1; part >= 0 && row >= first_row; part--, row--) {
            putf("\033[%d;1H\033[0m ", row);
            put(entry->error ? "\033[31m" : "", entry->error ? 5 : 0);
            put_fit_n(starts[part], lengths[part], width + 1);
            put("\033[0m", 4);
        }
        shown++;
    }
    for (; row >= first_row; row--)
        put_line(row, columns, "", "");
}

/* A box in the middle of the screen; returns nothing, draws over what is there */
static void draw_box(int lines, int columns, const char *title, const char *body,
                     const char *keys_text, bool icon)
{
    const char *starts[14];
    size_t lengths[14];
    int width = columns - 8 < 72 ? columns - 8 : 72;
    int indent = icon ? ICON_WIDTH : 0;
    int body_lines = wrap_text(body, width - 4 - indent, starts, lengths, 14);
    for (; icon && body_lines < 3; body_lines++)
        lengths[body_lines] = 0;    /* room for the icon above the keys */
    int height = body_lines + 4;    /* border, blank, keys, border */
    int top = (lines - height) / 2;
    int left = (columns - width) / 2 + 1;

    putf("\033[%d;%dH\033[0;1m\u250c\u2500 %s ", top, left, title);
    for (int i = text_columns(title, strlen(title)) + 4; i < width - 1; i++)
        put("\u2500", 3);
    put("\u2510", 3);

    for (int i = 0; i < body_lines + 2; i++) {
        putf("\033[%d;%dH\033[0;1m\u2502\033[0m ", top + 1 + i, left);
        if (i < body_lines) {
            if (icon) {
                put("\033[1;36m", 7);
                put_fit(i < 3 ? FILE_ICON[i] : "", indent);
                put("\033[0m", 4);
            }
            put_fit_n(starts[i], lengths[i], width - 4 - indent);
        } else {
            put(i == body_lines + 1 ? "\033[1m" : "", i == body_lines + 1 ? 4 : 0);
            put_fit(i == body_lines + 1 ? keys_text : "", width - 4);
        }
        put("\033[0;1m \u2502", strlen("\033[0;1m \u2502"));
    }

    putf("\033[%d;%dH\033[0;1m\u2514", top + height - 1, left);
    for (int i = 1; i < width - 1; i++)
        put("\u2500", 3);
    put("\u2518\033[0m", strlen("\u2518\033[0m"));
}

static void render_locked(void)
{
    if (!active)
        return;
    int lines;
    int columns;
    if (!term_size(&lines, &columns))
        return;

    frame_len = 0;
    put("\033[?2026h", 8);      /* draw the frame at once where the terminal supports it */
    if (clear_next) {
        put("\033[2J", 4);
        clear_next = false;
    }

    if (lines < MIN_LINES || columns < MIN_COLUMNS) {
        put("\033[2J", 4);
        put_line(1, columns, "", " Make the window bigger to use DropOff.");
        put("\033[?2026l", 8);
        term_write(frame, frame_len);
        return;
    }

    draw_header(columns);
    put_line(2, columns, "", "");

    /* Heights: content, a gap, transfers, the log, and the key hints at the bottom */
    int used_rows = 0;
    for (int i = 0; i < MAX_ROWS; i++)
        used_rows += rows[i].used;
    int transfer_lines = 1 + (used_rows > 0 ? used_rows : 1);

    const char *note_starts[8];
    size_t note_lengths[8];
    int note_lines = wrap_text(view.note, columns - 2, note_starts, note_lengths, 8);
    int body = view.mode == MODE_MENU ? view.count : view.mode == MODE_TEXT ? 2 : 0;
    int need = 1 + note_lines + (body > 0 ? 1 + body : 0);
    int room = lines - 2 - 1 - 1 - transfer_lines - 3;
    int content = need < room ? need : room;
    int log_lines_shown = lines - 2 - content - 1 - transfer_lines - 1;

    int row = 3;
    int end = 3 + content;
    char line[ITEM_LEN + 16];
    snprintf(line, sizeof(line), " %s", view.title);
    put_line(row++, columns, "\033[1m", line);
    for (int i = 0; i < note_lines && row < end; i++) {
        char text[NOTE_LEN + 2] = " ";
        size_t length = note_lengths[i] < NOTE_LEN - 1 ? note_lengths[i] : NOTE_LEN - 1;
        memcpy(text + 1, note_starts[i], length);
        text[length + 1] = '\0';
        put_line(row++, columns, "\033[2m", text);
    }
    if (body > 0 && row < end)
        put_line(row++, columns, "", "");

    int cursor_row = 0;
    int cursor_column = 0;
    if (view.mode == MODE_MENU) {
        int visible = end - row;
        if (view.selected < view.top)
            view.top = view.selected;
        if (visible > 0 && view.selected >= view.top + visible)
            view.top = view.selected - visible + 1;
        /* The logo needs the blank line and four items, and the list must fit whole */
        bool boxed = ask.active || view.confirm != NULL;    /* a box would cut through it */
        bool logo = view.logo && !boxed && content == need && end - (row - 1) >= LOGO_LINES;
        int logo_top = end - LOGO_LINES;
        for (int i = view.top; i < view.count && row < end; i++) {
            bool chosen = i == view.selected;
            snprintf(line, sizeof(line), " %s %s", chosen ? "\u276f" : " ", view.items[i]);
            put_line(row++, logo ? columns - LOGO_WIDTH - 2 : columns, chosen ? "\033[1;7m" : "", line);
        }
        for (int i = 0; logo && i < LOGO_LINES; i++) {
            putf("\033[%d;%dH\033[1;36m%s\033[0m", logo_top + i, columns - LOGO_WIDTH, LOGO[i]);
        }
    } else if (view.mode == MODE_TEXT && row + 1 < end + 1) {
        snprintf(line, sizeof(line), " %s", view.label);
        put_line(row++, columns, "", line);

        /* Scroll the field sideways so the cursor stays visible */
        int width = columns - 5;
        int before = text_columns(view.field, view.cursor);
        int skip = before >= width ? before - width + 1 : 0;
        const char *shown = view.field + bytes_for_columns(view.field, skip);
        putf("\033[%d;1H\033[0;1m \u276f \033[0m", row);
        put_fit(shown, columns - 3);
        cursor_row = row++;
        cursor_column = 4 + before - skip;
    }
    while (row < end)
        put_line(row++, columns, "", "");

    put_line(row++, columns, "", "");
    put_rule(row++, columns, "Transfers");
    if (used_rows == 0) {
        if (listening) {
            pulse_shown = (int)(util_elapsed_ms(&pulse_start) / PULSE_MS % 4);
            putf("\033[%d;1H\033[0m \033[1;36m%s\033[0;2m  ", row, PULSE[pulse_shown]);
            put_fit("No transfers right now.", columns - 10);
            put("\033[0m", 4);
            row++;
        } else {
            put_line(row++, columns, "\033[2m", " No transfers right now.");
        }
    } else {
        for (int i = 0; i < MAX_ROWS; i++) {
            if (!rows[i].used)
                continue;
            format_row(&rows[i], columns, line, sizeof(line));
            put_line(row++, columns, "", line);
        }
    }

    put_rule(row++, columns, "Activity");
    draw_log(row, log_lines_shown - 1, columns);

    char hints[256];
    snprintf(hints, sizeof(hints), " %s", view.hints);
    put_line(lines, columns - 1, "\033[7m", hints);

    if (ask.active) {
        long left_ms = ask.timeout_ms - util_elapsed_ms(&ask.start);
        char keys_text[96];
        snprintf(keys_text, sizeof(keys_text), "[y] Accept    [n] Decline    (declines in %ld s)",
                 left_ms > 0 ? (left_ms + 999) / 1000 : 0);
        draw_box(lines, columns, ask.title, ask.body, keys_text, true);
        cursor_row = 0;
    } else if (view.confirm != NULL) {
        draw_box(lines, columns, view.confirm_title, view.confirm, "[y] Yes    [n] No", false);
        cursor_row = 0;
    }

    if (cursor_row > 0)
        putf("\033[%d;%dH\033[?25h", cursor_row, cursor_column);
    else
        put("\033[?25l", 6);
    put("\033[?2026l", 8);
    term_write(frame, frame_len);
}

/* ---- Captured output ---- */

static void commit_line(int stream)
{
    if (partial_len[stream] == 0)
        return;     /* the plain menu's blank spacing lines */
    struct LogLine *entry = &log_lines[log_count % LOG_CAPACITY];
    entry->error = stream == 1;
    memcpy(entry->text, partial[stream], partial_len[stream]);
    entry->text[partial_len[stream]] = '\0';
    partial_len[stream] = 0;
    log_count++;
}

static void add_output(int stream, const char *data, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        char character = data[i];
        if (character == '\n') {
            commit_line(stream);
            continue;
        }
        if (character == '\t')
            character = ' ';
        if ((unsigned char)character < 0x20)
            continue;
        if (partial_len[stream] + 1 >= LOG_LINE_LEN)
            commit_line(stream);
        partial[stream][partial_len[stream]++] = character;
    }
}

static void *read_output(void *argument)
{
    (void)argument;
    struct pollfd streams[2] = {
        { .fd = out_pipe[0], .events = POLLIN },
        { .fd = err_pipe[0], .events = POLLIN },
    };
    int open = 2;
    while (open > 0) {
        if (poll(streams, 2, -1) < 0)
            continue;
        for (int i = 0; i < 2; i++) {
            if (streams[i].fd < 0 || streams[i].revents == 0)
                continue;
            char buffer[4096];
            ssize_t count = read(streams[i].fd, buffer, sizeof(buffer));
            if (count <= 0) {
                close(streams[i].fd);
                streams[i].fd = -1;     /* poll skips it from now on */
                open--;
                continue;
            }
            pthread_mutex_lock(&lock);
            add_output(i, buffer, (size_t)count);
            render_locked();
            pthread_mutex_unlock(&lock);
        }
    }
    return NULL;
}

/* ---- Keys ---- */

static void *read_keys(void *argument)
{
    (void)argument;
    int lines = 0;
    int columns = 0;
    while (!atomic_load(&stopping)) {
        int key = term_read_key(KEY_POLL_MS);

        pthread_mutex_lock(&lock);
        int new_lines;
        int new_columns;
        if (term_size(&new_lines, &new_columns) && (new_lines != lines || new_columns != columns)) {
            lines = new_lines;
            columns = new_columns;
            clear_next = true;
            render_locked();
        }

        /* Move the pulse when its step changed and the Transfers line shows it */
        bool idle = true;
        for (int i = 0; i < MAX_ROWS; i++)
            idle = idle && !rows[i].used;
        if (listening && idle && util_elapsed_ms(&pulse_start) / PULSE_MS % 4 != pulse_shown)
            render_locked();

        /* Ctrl+C cancels running transfers, an open question included */
        if (key == KEY_NONE || (key == KEY_CTRL_C && util_cancel_request())) {
            pthread_mutex_unlock(&lock);
            continue;
        }

        if (ask.active) {
            if (key == 'y' || key == 'Y')
                ask.answer = UI_YES;
            else if (key == 'n' || key == 'N' || key == KEY_ESC)
                ask.answer = UI_NO;
        } else if (key_count < KEY_QUEUE_LEN) {
            keys[(key_head + key_count) % KEY_QUEUE_LEN] = key;
            key_count++;
        }
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&lock);

        if (key == KEY_EOF) {
            pthread_mutex_lock(&lock);
            keys_closed = true;
            pthread_cond_broadcast(&changed);
            pthread_mutex_unlock(&lock);
            break;
        }
    }
    return NULL;
}

/* Caller holds the lock */
static int next_key_locked(void)
{
    while (key_count == 0) {
        if (keys_closed)
            return KEY_EOF;
        pthread_cond_wait(&changed, &lock);
    }
    int key = keys[key_head];
    key_head = (key_head + 1) % KEY_QUEUE_LEN;
    key_count--;
    return key;
}

/* Keys pressed while a search or send ran were not meant for the next screen */
static void start_screen_locked(enum Mode mode, const char *title, const char *note,
                                const char *hints)
{
    if (drop_keys) {
        key_count = 0;
        drop_keys = false;
    }
    view.mode = mode;
    view.logo = false;
    view.confirm = NULL;
    snprintf(view.title, sizeof(view.title), "%s", title);
    snprintf(view.note, sizeof(view.note), "%s", note != NULL ? note : "");
    snprintf(view.hints, sizeof(view.hints), "%s", hints);
}

/* ---- Splash ---- */

static void draw_splash(int lines, int columns, int fall)
{
    frame_len = 0;
    put("\033[?2026h\033[2J", 12);
    int top = (lines - SPLASH_LINES) / 2 + 1;
    int left = (columns - SPLASH_WIDTH) / 2 + 1;
    for (int i = 0; i < SPLASH_LINES; i++) {
        size_t split = bytes_for_columns(SPLASH[i], SPLASH_SPLIT);
        if (top + i - fall >= 1) {
            putf("\033[%d;%dH\033[0m", top + i - fall, left);
            put(SPLASH[i], split);
        }
        if (SPLASH[i][split] != '\0') {
            putf("\033[%d;%dH%s", top + i, left + SPLASH_SPLIT, i < 7 ? "\033[1;36m" : "\033[0;2m");
            put(SPLASH[i] + split, strlen(SPLASH[i] + split));
        }
    }
    put("\033[0m\033[?2026l", 12);
    term_write(frame, frame_len);
}

/* The parachute floats down; any key skips the rest */
static void play_splash(int lines, int columns)
{
    if (columns < SPLASH_WIDTH + 2 || lines < SPLASH_LINES + 2)
        return;
    for (int fall = (lines + SPLASH_LINES) / 2; fall >= 0; fall--) {
        draw_splash(lines, columns, fall);
        if (term_read_key(SPLASH_STEP_MS) != KEY_NONE)
            return;
    }
    term_read_key(SPLASH_HOLD_MS);
}

/* ---- Public ---- */

bool ui_start(const char *nickname)
{
    const char *term = getenv("TERM");
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || term == NULL ||
        strcmp(term, "dumb") == 0)
        return false;

    tty_fd = dup(STDOUT_FILENO);
    saved_err = dup(STDERR_FILENO);
    int lines;
    int columns;
    if (tty_fd < 0 || saved_err < 0 || pipe(out_pipe) < 0 || pipe(err_pipe) < 0 ||
        term_open(tty_fd) < 0)
        goto fail;
    if (!term_size(&lines, &columns) || lines < MIN_LINES || columns < MIN_COLUMNS) {
        term_close();
        goto fail;
    }

    clock_gettime(CLOCK_MONOTONIC, &pulse_start);
    play_splash(lines, columns);

    /* From here on, everything printed lands in the activity log */
    fflush(stdout);
    fflush(stderr);
    dup2(out_pipe[1], STDOUT_FILENO);
    dup2(err_pipe[1], STDERR_FILENO);
    close(out_pipe[1]);
    close(err_pipe[1]);

    pthread_mutex_lock(&lock);
    snprintf(nickname_text, sizeof(nickname_text), "%s", nickname);
    active = true;
    start_screen_locked(MODE_BUSY, "Starting", NULL, "");
    pthread_mutex_unlock(&lock);

    util_start_thread(read_output, NULL, false, &log_thread);
    util_start_thread(read_keys, NULL, false, &key_thread);
    atexit(ui_stop);
    return true;

fail:
    for (int i = 0; i < 2; i++) {
        if (out_pipe[i] >= 0)
            close(out_pipe[i]);
        if (err_pipe[i] >= 0)
            close(err_pipe[i]);
        out_pipe[i] = err_pipe[i] = -1;
    }
    if (tty_fd >= 0)
        close(tty_fd);
    if (saved_err >= 0)
        close(saved_err);
    tty_fd = saved_err = -1;
    return false;
}

void ui_stop(void)
{
    pthread_mutex_lock(&lock);
    bool was_active = active;
    active = false;
    pthread_mutex_unlock(&lock);
    if (!was_active)
        return;

    /* Putting the terminal back closes the pipes, which ends the log thread */
    atomic_store(&stopping, true);
    fflush(stdout);
    fflush(stderr);
    dup2(tty_fd, STDOUT_FILENO);
    dup2(saved_err, STDERR_FILENO);
    pthread_join(log_thread, NULL);
    pthread_join(key_thread, NULL);
    term_close();
    close(tty_fd);
    close(saved_err);
}

bool ui_active(void)
{
    pthread_mutex_lock(&lock);
    bool result = active;
    pthread_mutex_unlock(&lock);
    return result;
}

void ui_set_status(const char *text, bool receiving)
{
    listening = receiving;
    pthread_mutex_lock(&lock);
    snprintf(status_text, sizeof(status_text), "%s", text);
    render_locked();
    pthread_mutex_unlock(&lock);
}

int ui_transfer_begin(const char *label, const char *name)
{
    int found = -1;
    pthread_mutex_lock(&lock);
    for (int i = 0; active && i < MAX_ROWS && found < 0; i++) {
        if (!rows[i].used) {
            found = i;
            rows[i] = (struct Row){ .used = true };
            snprintf(rows[i].label, sizeof(rows[i].label), "%s", label);
            snprintf(rows[i].name, sizeof(rows[i].name), "%s", name);
            render_locked();
        }
    }
    pthread_mutex_unlock(&lock);
    return found;
}

void ui_transfer_update(int row, int percent, const char *detail)
{
    if (row < 0 || row >= MAX_ROWS)
        return;
    pthread_mutex_lock(&lock);
    rows[row].percent = percent;
    snprintf(rows[row].detail, sizeof(rows[row].detail), "%s", detail);
    render_locked();
    pthread_mutex_unlock(&lock);
}

void ui_transfer_end(int row)
{
    if (row < 0 || row >= MAX_ROWS)
        return;
    pthread_mutex_lock(&lock);
    rows[row].used = false;
    render_locked();
    pthread_mutex_unlock(&lock);
}

int ui_menu(const char *title, const char *note, const char *const *items, int count,
            int *selected, const char *keys_allowed, int *key, const char *hints, bool logo)
{
    pthread_mutex_lock(&lock);
    if (!active) {
        pthread_mutex_unlock(&lock);
        return UI_QUIT;
    }
    char hint_text[192];
    snprintf(hint_text, sizeof(hint_text), "\u2191\u2193 move   Enter select   %s",
             hints != NULL ? hints : "Esc back");
    start_screen_locked(MODE_MENU, title, note, hint_text);
    view.logo = logo;
    view.count = count < MAX_ITEMS ? count : MAX_ITEMS;
    for (int i = 0; i < view.count; i++)
        snprintf(view.items[i], sizeof(view.items[i]), "%s", items[i]);
    view.selected = *selected >= 0 && *selected < view.count ? *selected : 0;
    view.top = 0;

    int result;
    while (true) {
        render_locked();
        int pressed = next_key_locked();
        int last = view.count - 1;
        if (pressed == KEY_UP) {
            view.selected = view.selected > 0 ? view.selected - 1 : last;
        } else if (pressed == KEY_DOWN) {
            view.selected = view.selected < last ? view.selected + 1 : 0;
        } else if (pressed == KEY_HOME || pressed == KEY_PAGE_UP) {
            view.selected = 0;
        } else if (pressed == KEY_END || pressed == KEY_PAGE_DOWN) {
            view.selected = last > 0 ? last : 0;
        } else if (pressed == KEY_ENTER || pressed == KEY_RIGHT) {
            if (view.count > 0) {
                *key = KEY_ENTER;
                result = view.selected;
                break;
            }
        } else if (pressed > 0 && pressed < 128 && keys_allowed != NULL &&
                   strchr(keys_allowed, pressed) != NULL) {
            *key = pressed;
            result = view.selected;
            break;
        } else if (pressed >= '1' && pressed <= '9' && pressed - '1' < view.count) {
            *key = KEY_ENTER;
            result = view.selected = pressed - '1';
            break;
        } else if (pressed == KEY_ESC || pressed == KEY_LEFT || pressed == KEY_BACKSPACE ||
                   pressed == KEY_CTRL_C || pressed == 'q') {
            result = UI_BACK;
            break;
        } else if (pressed == KEY_EOF) {
            result = UI_QUIT;
            break;
        }
    }
    *selected = view.selected;
    pthread_mutex_unlock(&lock);
    return result;
}

/* Byte offset of the character before or after cursor in UTF-8 text */
static size_t step_back(const char *text, size_t cursor)
{
    while (cursor > 0 && ((unsigned char)text[--cursor] & 0xc0) == 0x80)
        ;
    return cursor;
}

static size_t step_forward(const char *text, size_t cursor)
{
    if (text[cursor] == '\0')
        return cursor;
    cursor++;
    while (((unsigned char)text[cursor] & 0xc0) == 0x80)
        cursor++;
    return cursor;
}

int ui_text(const char *title, const char *note, const char *label, char *text,
            size_t capacity, UiComplete complete)
{
    pthread_mutex_lock(&lock);
    if (!active) {
        pthread_mutex_unlock(&lock);
        return UI_QUIT;
    }
    if (capacity > sizeof(view.field))
        capacity = sizeof(view.field);
    start_screen_locked(MODE_TEXT, title, note,
                        complete != NULL ? "Enter confirm   Tab complete   Esc back"
                                         : "Enter confirm   Esc back");
    snprintf(view.label, sizeof(view.label), "%s", label);
    char original_note[NOTE_LEN];
    snprintf(original_note, sizeof(original_note), "%s", view.note);
    snprintf(view.field, capacity, "%s", text);
    view.cursor = strlen(view.field);

    int result;
    while (true) {
        render_locked();
        int pressed = next_key_locked();
        size_t length = strlen(view.field);
        if (pressed == KEY_ENTER) {
            snprintf(text, capacity, "%s", view.field);
            result = 0;
            break;
        } else if (pressed == KEY_ESC || pressed == KEY_CTRL_C) {
            result = UI_BACK;
            break;
        } else if (pressed == KEY_EOF) {
            result = UI_QUIT;
            break;
        } else if (pressed == KEY_LEFT) {
            view.cursor = step_back(view.field, view.cursor);
        } else if (pressed == KEY_RIGHT) {
            view.cursor = step_forward(view.field, view.cursor);
        } else if (pressed == KEY_HOME) {
            view.cursor = 0;
        } else if (pressed == KEY_END) {
            view.cursor = length;
        } else if (pressed == KEY_CTRL_U) {
            view.field[0] = '\0';
            view.cursor = 0;
        } else if (pressed == KEY_BACKSPACE && view.cursor > 0) {
            size_t start = step_back(view.field, view.cursor);
            memmove(view.field + start, view.field + view.cursor, length - view.cursor + 1);
            view.cursor = start;
        } else if (pressed == KEY_DELETE && view.cursor < length) {
            size_t end = step_forward(view.field, view.cursor);
            memmove(view.field + view.cursor, view.field + end, length - end + 1);
        } else if (pressed == KEY_TAB && complete != NULL) {
            char choices[NOTE_LEN] = "";
            complete(view.field, capacity, choices, sizeof(choices));
            /* Keep the help text unless there is something to say about the matches */
            snprintf(view.note, sizeof(view.note), "%s", choices[0] != '\0' ? choices : original_note);
            view.cursor = strlen(view.field);
        } else if (pressed >= 0x20 && pressed < 0x100 && length + 1 < capacity) {
            memmove(view.field + view.cursor + 1, view.field + view.cursor, length - view.cursor + 1);
            view.field[view.cursor++] = (char)pressed;
        }
    }
    pthread_mutex_unlock(&lock);
    return result;
}

bool ui_confirm(const char *title, const char *question)
{
    pthread_mutex_lock(&lock);
    if (!active) {
        pthread_mutex_unlock(&lock);
        return false;
    }
    snprintf(view.confirm_title, sizeof(view.confirm_title), "%s", title);
    view.confirm = question;
    bool result;
    while (true) {
        render_locked();
        int pressed = next_key_locked();
        if (pressed == 'y' || pressed == 'Y') {
            result = true;
            break;
        }
        if (pressed == 'n' || pressed == 'N' || pressed == KEY_ESC || pressed == KEY_CTRL_C ||
            pressed == KEY_EOF) {
            result = false;
            break;
        }
    }
    view.confirm = NULL;
    render_locked();
    pthread_mutex_unlock(&lock);
    return result;
}

void ui_busy(const char *title, const char *note)
{
    pthread_mutex_lock(&lock);
    start_screen_locked(MODE_BUSY, title, note, "Ctrl+C cancel");
    drop_keys = true;
    render_locked();
    pthread_mutex_unlock(&lock);
}

enum UiAnswer ui_ask(const char *title, const char *body, long timeout_ms, unsigned cancel_base)
{
    pthread_mutex_lock(&lock);
    if (!active) {
        pthread_mutex_unlock(&lock);
        return UI_NO;
    }
    while (ask.active)
        pthread_cond_wait(&changed, &lock);

    ask.active = true;
    ask.answer = -1;
    snprintf(ask.title, sizeof(ask.title), "%s", title);
    snprintf(ask.body, sizeof(ask.body), "%s", body);
    clock_gettime(CLOCK_MONOTONIC, &ask.start);
    ask.timeout_ms = timeout_ms;
    term_write("\a", 1);

    enum UiAnswer result;
    while (true) {
        if (ask.answer >= 0) {
            result = (enum UiAnswer)ask.answer;
            break;
        }
        if (util_cancel_count() != cancel_base) {
            result = UI_CANCELLED;
            break;
        }
        if (util_elapsed_ms(&ask.start) >= timeout_ms) {
            result = UI_TIMEOUT;
            break;
        }
        render_locked();

        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += ASK_REDRAW_MS * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&changed, &lock, &deadline);
    }

    ask.active = false;
    pthread_cond_broadcast(&changed);
    render_locked();
    pthread_mutex_unlock(&lock);
    return result;
}
