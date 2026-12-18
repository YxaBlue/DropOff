#ifndef DROPOFF_UTIL_H
#define DROPOFF_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define DEVICE_ID_LEN 16            /* Random device ID created once per device */
#define DEVICE_ID_HEX_LEN (DEVICE_ID_LEN * 2)
#define MAX_NICKNAME_LEN 32
#define PATH_BUF_LEN 4096
#define NO_CANCEL 0xFFFFFFFFu       /* cancel_base value that disables the Ctrl+C check */

/* Copy a string into a fixed buffer, failing instead of truncating */
int util_copy_text(char *destination, size_t capacity, const char *source);

/* Check that a nickname has 1 to 32 letters, digits, '.', '_' or '-' */
bool util_nickname_is_valid(const char *nickname);

/* Fill a buffer with random bytes from the kernel */
int util_random_bytes(void *buffer, size_t length);

/* Convert a device ID to and from lowercase hexadecimal text */
void util_hex_encode(const unsigned char id[DEVICE_ID_LEN], char hex[DEVICE_ID_HEX_LEN + 1]);
int util_hex_decode(const char *hex, unsigned char id[DEVICE_ID_LEN]);

/* Build the path of a file in ~/.dropoff, creating the directory if needed */
int util_config_path(const char *name, char *path, size_t capacity);

/* Build the path of ~/DropOff (where received files go), creating it if needed */
int util_receive_dir(char *path, size_t capacity);

/* True if the text is non-empty and has only printable ASCII characters (0x20 to 0x7E) */
bool util_is_printable_ascii(const char *text);

/* Keep only the last path component of an offered name; fail for empty, "." or ".." */
int util_sanitize_filename(const char *offered, char *output, size_t capacity);

/* directory/filename, or "name (1).ext", "name (2).ext"... if taken. Returns 0, or -1 if none fits. */
int util_free_path(const char *directory, const char *filename, char *path, size_t capacity);

/* Free bytes available to normal users on the filesystem that holds a directory */
int util_free_space(const char *directory, uint64_t *bytes);

/* Milliseconds since a CLOCK_MONOTONIC start time */
long util_elapsed_ms(const struct timespec *start);

/* Start a detached thread with SIGINT blocked so Ctrl+C always reaches the main thread */
int util_start_thread(void *(*function)(void *), void *argument, bool detached, void *thread_out);

/* While any begin/end pair is open, Ctrl+C only bumps util_cancel_count() (cancelling
 * transfers); otherwise it quits. */
int util_install_signals(void);
void util_cancel_begin(void);
void util_cancel_end(void);
unsigned util_cancel_count(void);
/* "1.5 MiB" style text for a byte count */
void util_format_bytes(double bytes, char *text, size_t capacity);

/* Ctrl+C pressed as a key: cancel like SIGINT does. Returns false when nothing runs. */
bool util_cancel_request(void);

/* Progress of one transfer: "X of Y bytes (P%), speed, time left" */
struct Progress {
    const char *label;
    const char *name;
    uint32_t transfer_id;
    uint64_t total;
    struct timespec started;
    struct timespec last_print;
    int last_percent;
    bool printed;
    bool interactive;
    int ui_row;                 /* Row in the terminal panel, or -1 */
};

void util_progress_start(struct Progress *progress, const char *label, const char *name,
                         uint32_t transfer_id, uint64_t total);
void util_progress_update(struct Progress *progress, uint64_t done);
void util_progress_abort(struct Progress *progress);

#endif /* DROPOFF_UTIL_H */
