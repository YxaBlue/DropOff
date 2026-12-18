#include "util.h"

#include "ui.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define PROGRESS_INTERVAL_MS 100    /* Redraw a terminal progress line at most this often */
#define PROGRESS_STEP_PERCENT 10    /* Log a progress line every 10% when output is not a terminal */
#define MAX_FILE_COPIES 999         /* Highest "(n)" tried for a taken name */
#define PROGRESS_RATE_MIN_MS 200    /* Too early to estimate a speed before this */

static atomic_uint sigint_count = 0;     /* Lock-free atomics are safe in a signal handler */
static atomic_int cancel_users = 0;      /* Open begin/end pairs */

int util_copy_text(char *destination, size_t capacity, const char *source)
{
    size_t length = strlen(source);
    if (length >= capacity)
        return -1;

    memcpy(destination, source, length + 1);
    return 0;
}

bool util_nickname_is_valid(const char *nickname)
{
    size_t length = strlen(nickname);
    if (length == 0 || length > MAX_NICKNAME_LEN)
        return false;

    /* Only characters that are safe to print and to store in peers.conf */
    for (size_t i = 0; i < length; i++) {
        unsigned char character = (unsigned char)nickname[i];
        if (!isalnum(character) && character != '.' && character != '_' && character != '-')
            return false;
    }

    return true;
}

int util_random_bytes(void *buffer, size_t length)
{
    FILE *source = fopen("/dev/urandom", "rb");
    if (source == NULL) {
        perror("Unable to open /dev/urandom");
        return -1;
    }

    size_t count = fread(buffer, 1, length, source);
    fclose(source);
    if (count != length) {
        fprintf(stderr, "Unable to read random bytes.\n");
        return -1;
    }

    return 0;
}

void util_hex_encode(const unsigned char id[DEVICE_ID_LEN], char hex[DEVICE_ID_HEX_LEN + 1])
{
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < DEVICE_ID_LEN; i++) {
        hex[i * 2] = digits[id[i] >> 4];
        hex[i * 2 + 1] = digits[id[i] & 0x0F];
    }
    hex[DEVICE_ID_HEX_LEN] = '\0';
}

/* Return the value of one hexadecimal digit, or -1 if it is not one */
static int hex_digit(char character)
{
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

int util_hex_decode(const char *hex, unsigned char id[DEVICE_ID_LEN])
{
    if (strlen(hex) != DEVICE_ID_HEX_LEN)
        return -1;

    for (int i = 0; i < DEVICE_ID_LEN; i++) {
        int high = hex_digit(hex[i * 2]);
        int low = hex_digit(hex[i * 2 + 1]);
        if (high < 0 || low < 0)
            return -1;
        id[i] = (unsigned char)(high * 16 + low);
    }

    return 0;
}

/* Build "$HOME/<directory>[/<name>]", creating the directory with the given mode */
static int home_path(const char *directory, const char *name, mode_t mode, char *path,
                     size_t capacity)
{
    const char *home = getenv("HOME");
    if (home == NULL || home[0] == '\0') {
        fprintf(stderr, "HOME is not set, so DropOff cannot find ~/%s.\n", directory);
        return -1;
    }

    int length = snprintf(path, capacity, "%s/%s", home, directory);
    if (length < 0 || (size_t)length >= capacity) {
        fprintf(stderr, "The path to ~/%s is too long.\n", directory);
        return -1;
    }
    if (mkdir(path, mode) < 0 && errno != EEXIST) {
        fprintf(stderr, "Unable to create ~/%s: %s\n", directory, strerror(errno));
        return -1;
    }

    if (name != NULL) {
        length = snprintf(path, capacity, "%s/%s/%s", home, directory, name);
        if (length < 0 || (size_t)length >= capacity) {
            fprintf(stderr, "The path to ~/%s/%s is too long.\n", directory, name);
            return -1;
        }
    }

    return 0;
}

int util_config_path(const char *name, char *path, size_t capacity)
{
    /* The settings hold the device ID, so only this user may read them */
    return home_path(".dropoff", name, 0700, path, capacity);
}

int util_receive_dir(char *path, size_t capacity)
{
    return home_path("DropOff", NULL, 0755, path, capacity);
}

bool util_is_printable_ascii(const char *text)
{
    if (text[0] == '\0')
        return false;

    for (const char *c = text; *c != '\0'; c++) {
        if ((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7E)
            return false;
    }

    return true;
}

int util_sanitize_filename(const char *offered, char *output, size_t capacity)
{
    /* Strip directories so a sender cannot write outside the receive folder */
    const char *name = strrchr(offered, '/');
    name = name == NULL ? offered : name + 1;

    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return -1;

    /* The protocol only allows ASCII text, so anything else is a malformed offer */
    if (!util_is_printable_ascii(name))
        return -1;

    return util_copy_text(output, capacity, name);
}

int util_free_path(const char *directory, const char *filename, char *path, size_t capacity)
{
    /* "notes.txt" -> "notes (1).txt"; ".bashrc" has no extension */
    const char *dot = strrchr(filename, '.');
    if (dot == filename)
        dot = NULL;
    int stem = dot != NULL ? (int)(dot - filename) : (int)strlen(filename);
    const char *extension = dot != NULL ? dot : "";

    for (int copy = 0; copy <= MAX_FILE_COPIES; copy++) {
        char name[NAME_MAX + 1];
        int length;
        if (copy == 0) {
            length = snprintf(name, sizeof(name), "%s", filename);
        } else {
            // Reserve space for the copy number and keep the extension when it fits
            char suffix[16];
            int suffix_length = snprintf(suffix, sizeof(suffix), " (%d)", copy);
            if (suffix_length < 0 || (size_t)suffix_length >= sizeof(suffix))
                return -1;
            const char* kept_extension = extension;
            int kept_stem = stem;
            int room = NAME_MAX - suffix_length - (int)strlen(kept_extension);
            if (room < 1) {
                kept_extension = "";
                kept_stem = (int)strlen(filename);
                room = NAME_MAX - suffix_length;
            }
            if (kept_stem > room)
                kept_stem = room;
            length = snprintf(name, sizeof(name), "%.*s%s%s", kept_stem, filename, suffix,
                              kept_extension);
        }
        if (length < 0 || (size_t)length >= sizeof(name))
            return -1;
        length = snprintf(path, capacity, "%s/%s", directory, name);
        if (length < 0 || (size_t)length >= capacity)
            return -1;

        struct stat information;
        if (lstat(path, &information) < 0 && errno == ENOENT)
            return 0;
    }
    return -1;
}

int util_free_space(const char *directory, uint64_t *bytes)
{
    struct statvfs information;
    if (statvfs(directory, &information) < 0) {
        perror("Unable to check free disk space");
        return -1;
    }

    /* f_bavail, not f_bfree: blocks reserved for root are not usable by us */
    *bytes = (uint64_t)information.f_bavail * (uint64_t)information.f_frsize;
    return 0;
}

long util_elapsed_ms(const struct timespec *start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long)(now.tv_sec - start->tv_sec) * 1000 + (now.tv_nsec - start->tv_nsec) / 1000000;
}

int util_start_thread(void *(*function)(void *), void *argument, bool detached, void *thread_out)
{
    /* New threads copy the creating thread's signal mask, so block SIGINT just for the create */
    sigset_t block;
    sigset_t previous;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    pthread_sigmask(SIG_BLOCK, &block, &previous);

    pthread_t thread;
    int error = pthread_create(&thread, NULL, function, argument);

    /* Restore the creating thread's mask so it still receives Ctrl+C */
    pthread_sigmask(SIG_SETMASK, &previous, NULL);
    if (error != 0) {
        fprintf(stderr, "Unable to start thread: %s\n", strerror(error));
        return -1;
    }

    if (detached)
        pthread_detach(thread);
    if (thread_out != NULL)
        *(pthread_t *)thread_out = thread;
    return 0;
}

static void handle_sigint(int signal_number)
{
    (void)signal_number;
    int saved_errno = errno;

    /* Nothing running: quit as usual */
    if (atomic_load(&cancel_users) == 0) {
        signal(SIGINT, SIG_DFL);
        raise(SIGINT);
    } else {
        atomic_fetch_add(&sigint_count, 1);
    }

    errno = saved_errno;
}

int util_install_signals(void)
{
    /* A write to a closed socket must return an error instead of killing the program */
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        perror("Unable to ignore SIGPIPE");
        return -1;
    }

    /* No SA_RESTART, so blocking calls return EINTR and can notice the cancel */
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_sigint;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) < 0) {
        perror("Unable to handle Ctrl+C");
        return -1;
    }

    return 0;
}

void util_cancel_begin(void)
{
    atomic_fetch_add(&cancel_users, 1);
}

void util_cancel_end(void)
{
    atomic_fetch_sub(&cancel_users, 1);
}

bool util_cancel_request(void)
{
    if (atomic_load(&cancel_users) == 0)
        return false;
    atomic_fetch_add(&sigint_count, 1);
    return true;
}

unsigned util_cancel_count(void)
{
    return atomic_load(&sigint_count);
}

void util_progress_start(struct Progress *progress, const char *label, const char *name,
                         uint32_t transfer_id, uint64_t total)
{
    progress->label = label;
    progress->name = name;
    progress->transfer_id = transfer_id;
    progress->total = total;
    progress->last_percent = -1;
    progress->printed = false;
    progress->interactive = isatty(STDOUT_FILENO) != 0;
    clock_gettime(CLOCK_MONOTONIC, &progress->started);
    progress->last_print = progress->started;
    /* Make the very first update print immediately */
    progress->last_print.tv_sec -= 1;
    progress->ui_row = ui_transfer_begin(label, name);
}

/* 1536 -> "1.5 KiB" */
void util_format_bytes(double bytes, char *text, size_t capacity)
{
    static const char *units[] = { "B", "KiB", "MiB", "GiB" };
    int unit = 0;
    while (bytes >= 1024 && unit < 3) {
        bytes /= 1024;
        unit++;
    }
    snprintf(text, capacity, "%.1f %s", bytes, units[unit]);
}

/* 75 -> "1:15" */
static void format_duration(long seconds, char *text, size_t capacity)
{
    if (seconds >= 3600)
        snprintf(text, capacity, "%ld:%02ld:%02ld", seconds / 3600, seconds / 60 % 60, seconds % 60);
    else
        snprintf(text, capacity, "%ld:%02ld", seconds / 60, seconds % 60);
}

/* ", 12.3 MiB/s, 0:04 left" while running, ", 12.3 MiB/s, took 0:02" at the end */
static void format_speed(const struct Progress *progress, uint64_t done, bool finished,
                         char *text, size_t capacity)
{
    text[0] = '\0';
    long elapsed = util_elapsed_ms(&progress->started);
    if (elapsed < PROGRESS_RATE_MIN_MS || done == 0)
        return;

    double rate = (double)done * 1000.0 / (double)elapsed;
    char speed[32];
    char time[32];
    util_format_bytes(rate, speed, sizeof(speed));
    if (finished) {
        format_duration(elapsed / 1000, time, sizeof(time));
        snprintf(text, capacity, ", %s/s, took %s", speed, time);
    } else {
        format_duration((long)((double)(progress->total - done) / rate), time, sizeof(time));
        snprintf(text, capacity, ", %s/s, %s left", speed, time);
    }
}

void util_progress_update(struct Progress *progress, uint64_t done)
{
    bool finished = done >= progress->total;
    int percent = progress->total == 0 ? 100 : (int)(done * 100 / progress->total);

    if (progress->ui_row >= 0 && !finished) {
        if (util_elapsed_ms(&progress->last_print) < PROGRESS_INTERVAL_MS)
            return;
        char done_text[32];
        char total_text[32];
        char speed[96];
        util_format_bytes((double)done, done_text, sizeof(done_text));
        util_format_bytes((double)progress->total, total_text, sizeof(total_text));
        format_speed(progress, done, false, speed, sizeof(speed));
        char detail[192];
        snprintf(detail, sizeof(detail), "%s of %s%s", done_text, total_text, speed);
        ui_transfer_update(progress->ui_row, percent, detail);
        clock_gettime(CLOCK_MONOTONIC, &progress->last_print);
        return;
    }
    if (progress->ui_row >= 0) {
        /* Finished: free the panel row and log one line, like redirected output */
        ui_transfer_end(progress->ui_row);
        progress->ui_row = -1;
        progress->interactive = false;
        progress->last_percent = -1;
    }

    if (progress->interactive) {
        if (!finished && util_elapsed_ms(&progress->last_print) < PROGRESS_INTERVAL_MS)
            return;

        char speed[96];
        format_speed(progress, done, finished, speed, sizeof(speed));
        /* \033[K clears what is left of a longer previous line */
        printf("\r[%08" PRIx32 "] %s: %" PRIu64 " of %" PRIu64 " bytes (%d%%)%s\033[K%s",
               progress->transfer_id, progress->label, done, progress->total, percent, speed,
               finished ? "\n" : "");
        fflush(stdout);
        clock_gettime(CLOCK_MONOTONIC, &progress->last_print);
        progress->printed = !finished;
        return;
    }

    /* Redirected output: one line per 10% keeps logs readable */
    int step = percent / PROGRESS_STEP_PERCENT;
    if (!finished && step <= progress->last_percent / PROGRESS_STEP_PERCENT)
        return;
    if (progress->last_percent == percent)
        return;

    char speed[96];
    format_speed(progress, done, finished, speed, sizeof(speed));
    printf("[%08" PRIx32 "] %s: %" PRIu64 " of %" PRIu64 " bytes (%d%%)%s\n",
           progress->transfer_id, progress->label, done, progress->total, percent, speed);
    fflush(stdout);
    progress->last_percent = percent;
}

void util_progress_abort(struct Progress *progress)
{
    ui_transfer_end(progress->ui_row);
    progress->ui_row = -1;
    /* End the unfinished "\r" line so the next message starts on a new line */
    if (progress->interactive && progress->printed) {
        printf("\n");
        fflush(stdout);
    }
    progress->printed = false;
}
