#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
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

static atomic_uint sigint_count = 0;     /* Lock-free atomics are safe in a signal handler */
static atomic_int cancel_users = 0;      /* Transfers and receive modes that want Ctrl+C */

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

    /* With no transfer and no receive mode running, Ctrl+C keeps its normal meaning: quit */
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

unsigned util_cancel_count(void)
{
    return atomic_load(&sigint_count);
}

/* Keyboard input. One thread reads stdin and hands each line to exactly one caller, because
 * the menu and the questions about incoming files read the same keyboard at the same time.
 * A question (util_read_answer) gets the next line before the menu does. */

enum InputState {
    INPUT_EMPTY,            /* No line is waiting */
    INPUT_LINE,             /* input_line holds a line nobody has taken yet */
    INPUT_TOO_LONG,         /* A line did not fit and was discarded */
    INPUT_END               /* End of input; stays set */
};

static pthread_once_t input_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t input_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t input_changed = PTHREAD_COND_INITIALIZER;
static char input_line[PATH_BUF_LEN];
static enum InputState input_state = INPUT_EMPTY;
static int input_questions = 0;             /* Questions waiting for an answer right now */
static unsigned input_questions_asked = 0;  /* Lets the menu notice it should show its prompt again */

/* Read one line from stdin byte by byte, so nothing is left behind in a stdio buffer */
static enum InputState read_stdin_line(char *buffer, size_t capacity)
{
    size_t length = 0;
    bool too_long = false;
    while (true) {
        char character;
        ssize_t count = read(STDIN_FILENO, &character, 1);
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            perror("Unable to read input");
            return INPUT_END;
        }
        if (count == 0) {
            /* End of input: a last line without a newline still counts */
            if (length == 0 && !too_long)
                return INPUT_END;
            break;
        }

        if (character == '\n')
            break;

        /* Keep reading an oversized line so its tail is not taken as the next answer */
        if (length + 1 < capacity)
            buffer[length++] = character;
        else
            too_long = true;
    }

    buffer[length] = '\0';
    return too_long ? INPUT_TOO_LONG : INPUT_LINE;
}

static void *read_input(void *argument)
{
    (void)argument;
    char buffer[PATH_BUF_LEN];
    while (true) {
        enum InputState state = read_stdin_line(buffer, sizeof(buffer));

        pthread_mutex_lock(&input_lock);
        while (input_state != INPUT_EMPTY)
            pthread_cond_wait(&input_changed, &input_lock);
        memcpy(input_line, buffer, sizeof(input_line));
        input_state = state;
        pthread_cond_broadcast(&input_changed);
        pthread_mutex_unlock(&input_lock);

        if (state == INPUT_END)
            return NULL;
    }
}

static void start_input_reader(void)
{
    if (util_start_thread(read_input, NULL, true, NULL) < 0) {
        pthread_mutex_lock(&input_lock);
        input_state = INPUT_END;
        pthread_mutex_unlock(&input_lock);
    }
}

/* Wait on input_changed for at most wait_ms (called with input_lock held) */
static void wait_for_input(long wait_ms)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += wait_ms / 1000;
    deadline.tv_nsec += (wait_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&input_changed, &input_lock, &deadline);
}

static int take_line(const char *prompt, char *line, size_t capacity, int timeout_ms,
                     unsigned cancel_base, bool question)
{
    pthread_once(&input_once, start_input_reader);

    if (prompt != NULL) {
        printf("%s", prompt);
        fflush(stdout);
    }

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    pthread_mutex_lock(&input_lock);
    if (question) {
        input_questions++;
        input_questions_asked++;
        /* Text typed before the question was shown is not an answer to it */
        if (input_state == INPUT_LINE || input_state == INPUT_TOO_LONG) {
            input_state = INPUT_EMPTY;
            pthread_cond_broadcast(&input_changed);
        }
    }
    unsigned questions_seen = input_questions_asked;

    int result;
    while (true) {
        if (cancel_base != NO_CANCEL && util_cancel_count() != cancel_base) {
            result = UTIL_INTERRUPTED;
            break;
        }

        long wait_ms = 200;
        if (timeout_ms >= 0) {
            long remaining = timeout_ms - util_elapsed_ms(&start);
            if (remaining <= 0) {
                result = UTIL_TIMEOUT;
                break;
            }
            if (remaining < wait_ms)
                wait_ms = remaining;
        }

        if (input_state == INPUT_END) {
            result = UTIL_EOF;
            break;
        }

        /* While a question is open, the menu leaves the next line to it */
        bool waiting_line = input_state == INPUT_LINE || input_state == INPUT_TOO_LONG;
        if (waiting_line && (question || input_questions == 0)) {
            size_t length = strlen(input_line);
            if (input_state == INPUT_TOO_LONG || length >= capacity) {
                line[0] = '\0';
                result = UTIL_TOO_LONG;
            } else {
                memcpy(line, input_line, length + 1);
                result = UTIL_OK;
            }
            input_state = INPUT_EMPTY;
            pthread_cond_broadcast(&input_changed);
            break;
        }

        /* A question about an incoming file came and went: show this prompt again */
        if (!question && input_questions == 0 && questions_seen != input_questions_asked) {
            questions_seen = input_questions_asked;
            if (prompt != NULL) {
                printf("%s", prompt);
                fflush(stdout);
            }
        }

        wait_for_input(wait_ms);
    }

    if (question) {
        input_questions--;
        pthread_cond_broadcast(&input_changed);
    }
    pthread_mutex_unlock(&input_lock);
    return result;
}

int util_read_line(const char *prompt, char *line, size_t capacity, int timeout_ms,
                   unsigned cancel_base)
{
    return take_line(prompt, line, capacity, timeout_ms, cancel_base, false);
}

int util_read_answer(const char *prompt, char *line, size_t capacity, int timeout_ms,
                     unsigned cancel_base)
{
    return take_line(prompt, line, capacity, timeout_ms, cancel_base, true);
}

void util_progress_start(struct Progress *progress, const char *label, uint32_t transfer_id,
                         uint64_t total)
{
    progress->label = label;
    progress->transfer_id = transfer_id;
    progress->total = total;
    progress->last_percent = -1;
    progress->printed = false;
    progress->interactive = isatty(STDOUT_FILENO) != 0;
    clock_gettime(CLOCK_MONOTONIC, &progress->last_print);
    /* Make the very first update print immediately */
    progress->last_print.tv_sec -= 1;
}

void util_progress_update(struct Progress *progress, uint64_t done)
{
    bool finished = done >= progress->total;
    int percent = progress->total == 0 ? 100 : (int)(done * 100 / progress->total);

    if (progress->interactive) {
        if (!finished && util_elapsed_ms(&progress->last_print) < PROGRESS_INTERVAL_MS)
            return;

        printf("\r[%08" PRIx32 "] %s: %" PRIu64 " of %" PRIu64 " bytes (%d%%)%s",
               progress->transfer_id, progress->label, done, progress->total, percent,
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

    printf("[%08" PRIx32 "] %s: %" PRIu64 " of %" PRIu64 " bytes (%d%%)\n",
           progress->transfer_id, progress->label, done, progress->total, percent);
    fflush(stdout);
    progress->last_percent = percent;
}

void util_progress_abort(struct Progress *progress)
{
    /* End the unfinished "\r" line so the next message starts on a new line */
    if (progress->interactive && progress->printed) {
        printf("\n");
        fflush(stdout);
    }
    progress->printed = false;
}
