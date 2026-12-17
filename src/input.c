/* One thread owns stdin; incoming-file questions get the next line before the menu. */

#include "input.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

enum SlotState {
    SLOT_EMPTY,
    SLOT_LINE,
    SLOT_TOO_LONG,
    SLOT_END                /* Sticky */
};

static pthread_once_t input_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t input_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t input_changed = PTHREAD_COND_INITIALIZER;
static char input_line[PATH_BUF_LEN];
static enum SlotState slot_state = SLOT_EMPTY;
static int input_questions = 0;             /* Open questions; they get lines first */
static unsigned input_questions_asked = 0;  /* Tells the menu to redraw its prompt */

/* Byte by byte, so stdio buffers nothing */
static enum SlotState read_stdin_line(char* buffer, size_t capacity, unsigned* generation)
{
    size_t length = 0;
    bool too_long = false;
    pthread_mutex_lock(&input_lock);
    *generation = input_questions_asked;
    pthread_mutex_unlock(&input_lock);

    while (true) {
        // Wait without holding up prompts or other input consumers
        struct pollfd waiting = { .fd = STDIN_FILENO, .events = POLLIN };
        int ready = poll(&waiting, 1, -1);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            perror("Unable to wait for input");
            return SLOT_END;
        }

        // Read and label each byte while a question cannot change ownership
        pthread_mutex_lock(&input_lock);
        if (poll(&waiting, 1, 0) <= 0) {
            pthread_mutex_unlock(&input_lock);
            continue;
        }
        if (*generation != input_questions_asked) {
            length = 0;
            too_long = false;
            *generation = input_questions_asked;
        }
        char character;
        ssize_t count = read(STDIN_FILENO, &character, 1);
        int error = errno;
        pthread_mutex_unlock(&input_lock);
        if (count < 0) {
            if (error == EINTR || error == EAGAIN)
                continue;
            errno = error;
            perror("Unable to read input");
            return SLOT_END;
        }
        if (count == 0) {
            /* End of input: a last line without a newline still counts */
            if (length == 0 && !too_long)
                return SLOT_END;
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
    return too_long ? SLOT_TOO_LONG : SLOT_LINE;
}

static void *read_input(void *argument)
{
    (void)argument;
    char buffer[PATH_BUF_LEN];
    while (true) {
        unsigned generation;
        enum SlotState state = read_stdin_line(buffer, sizeof(buffer), &generation);

        pthread_mutex_lock(&input_lock);
        while (slot_state != SLOT_EMPTY && generation == input_questions_asked)
            pthread_cond_wait(&input_changed, &input_lock);

        // A buffered line from an earlier prompt cannot answer a new question
        if (state != SLOT_END && generation != input_questions_asked) {
            pthread_mutex_unlock(&input_lock);
            continue;
        }
        while (slot_state != SLOT_EMPTY)
            pthread_cond_wait(&input_changed, &input_lock);
        if (state != SLOT_END)
            memcpy(input_line, buffer, sizeof(input_line));
        slot_state = state;
        pthread_cond_broadcast(&input_changed);
        pthread_mutex_unlock(&input_lock);

        if (state == SLOT_END)
            return NULL;
    }
}

static void start_input_reader(void)
{
    if (util_start_thread(read_input, NULL, true, NULL) < 0) {
        pthread_mutex_lock(&input_lock);
        slot_state = SLOT_END;
        pthread_mutex_unlock(&input_lock);
    }
}

/* Caller holds input_lock */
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

// Caller holds input_lock so the reader cannot retain queued typeahead
static void discard_typeahead(void)
{
    if (isatty(STDIN_FILENO) && tcflush(STDIN_FILENO, TCIFLUSH) < 0)
        perror("Unable to discard old input");

    char buffer[PATH_BUF_LEN];
    struct pollfd waiting = { .fd = STDIN_FILENO, .events = POLLIN };
    while (poll(&waiting, 1, 0) > 0) {
        if (read(STDIN_FILENO, buffer, sizeof(buffer)) <= 0)
            break;
    }
}

static int take_line(const char *prompt, char *line, size_t capacity, int timeout_ms,
                     unsigned cancel_base, bool question)
{
    pthread_once(&input_once, start_input_reader);

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    pthread_mutex_lock(&input_lock);
    if (question) {
        input_questions++;
        input_questions_asked++;
        discard_typeahead();
        /* Drop type-ahead: it wasn't meant as an answer */
        if (slot_state == SLOT_LINE || slot_state == SLOT_TOO_LONG) {
            slot_state = SLOT_EMPTY;
            pthread_cond_broadcast(&input_changed);
        }
    }
    unsigned questions_seen = input_questions_asked;

    // Claim the next answer before showing its prompt
    if (prompt != NULL) {
        printf("%s", prompt);
        fflush(stdout);
    }

    int result;
    while (true) {
        if (cancel_base != NO_CANCEL && util_cancel_count() != cancel_base) {
            result = INPUT_INTERRUPTED;
            break;
        }

        long wait_ms = 200;
        if (timeout_ms >= 0) {
            long remaining = timeout_ms - util_elapsed_ms(&start);
            if (remaining <= 0) {
                result = INPUT_TIMEOUT;
                break;
            }
            if (remaining < wait_ms)
                wait_ms = remaining;
        }

        if (slot_state == SLOT_END) {
            result = INPUT_EOF;
            break;
        }

        bool waiting_line = slot_state == SLOT_LINE || slot_state == SLOT_TOO_LONG;
        if (waiting_line && (question || input_questions == 0)) {
            size_t length = strlen(input_line);
            if (slot_state == SLOT_TOO_LONG || length >= capacity) {
                line[0] = '\0';
                result = INPUT_TOO_LONG;
            } else {
                memcpy(line, input_line, length + 1);
                result = INPUT_OK;
            }
            slot_state = SLOT_EMPTY;
            pthread_cond_broadcast(&input_changed);
            break;
        }

        /* Redraw after a question */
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

int input_read_line(const char *prompt, char *line, size_t capacity, int timeout_ms,
                   unsigned cancel_base)
{
    return take_line(prompt, line, capacity, timeout_ms, cancel_base, false);
}

int input_read_answer(const char *prompt, char *line, size_t capacity, int timeout_ms,
                     unsigned cancel_base)
{
    return take_line(prompt, line, capacity, timeout_ms, cancel_base, true);
}
