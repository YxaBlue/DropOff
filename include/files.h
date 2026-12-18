#ifndef DROPOFF_FILES_H
#define DROPOFF_FILES_H

#include <stddef.h>

#define FILES_MAX 1000              /* Most files one send may queue */

/* Paths to send, sorted */
struct FileList {
    char **paths;
    size_t count;
    size_t capacity;
};

/* Expand what the user typed: a file, a folder (every file inside, recursively) or a glob
 * pattern such as *.jpg. Returns 0 with at least one file, or -1 after printing why. */
int files_collect(const char *input, struct FileList *list);
void files_free(struct FileList *list);

/* Tab completion for a typed path: extend text as far as the matches agree, and list
 * the choices in note when there are several */
void files_complete(char *text, size_t capacity, char *note, size_t note_capacity);

#endif /* DROPOFF_FILES_H */
