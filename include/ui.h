#ifndef DROPOFF_UI_H
#define DROPOFF_UI_H

/* Full-screen interface, used only when stdin and stdout are both terminals.
 * While it runs, stdout and stderr are captured into its activity log. */

#include <stdbool.h>
#include <stddef.h>

#define UI_BACK (-1)    /* Esc, Left, q, or Ctrl+C with nothing to cancel */
#define UI_QUIT (-2)    /* The terminal is gone */

enum UiAnswer { UI_YES, UI_NO, UI_TIMEOUT, UI_CANCELLED };

/* Fills in Tab completion for a text field and may explain it in note */
typedef void (*UiComplete)(char *text, size_t capacity, char *note, size_t note_capacity);

/* Returns false (and does nothing) when the terminal can't show it */
bool ui_start(const char *nickname);
void ui_stop(void);
bool ui_active(void);
/* Text at the right of the title bar; receiving makes the idle pulse move */
void ui_set_status(const char *text, bool receiving);

/* Transfer rows. ui_transfer_begin returns -1 when the interface is off or full. */
int ui_transfer_begin(const char *label, const char *name);
void ui_transfer_update(int row, int percent, const char *detail);
void ui_transfer_end(int row);

/* Screens for the main thread */

/* A list moved through with the arrow keys. Enter returns the chosen index with *key set to
 * KEY_ENTER; a key listed in keys returns the current index with *key set to that key.
 * Otherwise returns UI_BACK or UI_QUIT. *selected keeps the cursor between calls.
 * hints replaces "Esc back" in the key bar. logo draws the DropOff logo beside the list. */
int ui_menu(const char *title, const char *note, const char *const *items, int count,
            int *selected, const char *keys, int *key, const char *hints, bool logo);
/* A one-line text field, prefilled with text. Returns 0, UI_BACK or UI_QUIT. */
int ui_text(const char *title, const char *note, const char *label, char *text,
            size_t capacity, UiComplete complete);
bool ui_confirm(const char *title, const char *question);
/* Shows a screen that waits for work, such as a search or a send, without reading keys */
void ui_busy(const char *title, const char *note);

/* Asks to accept or decline over whatever is on screen; safe from any thread */
enum UiAnswer ui_ask(const char *title, const char *body, long timeout_ms, unsigned cancel_base);

#endif /* DROPOFF_UI_H */
