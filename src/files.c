#define _XOPEN_SOURCE 700           /* nftw */

#include "files.h"

#include <errno.h>
#include <ftw.h>
#include <glob.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define WALK_OPEN_DIRS 16

static struct FileList *walking;    /* nftw has no user argument; main thread only */
static bool too_many;

static int add_file(struct FileList *list, const char *path)
{
    if (list->count >= FILES_MAX) {
        too_many = true;
        return -1;
    }
    if (list->count == list->capacity) {
        size_t capacity = list->capacity == 0 ? 16 : list->capacity * 2;
        char **paths = realloc(list->paths, capacity * sizeof(*paths));
        if (paths == NULL) {
            perror("Unable to list files");
            return -1;
        }
        list->paths = paths;
        list->capacity = capacity;
    }

    char *copy = strdup(path);
    if (copy == NULL) {
        perror("Unable to list files");
        return -1;
    }
    list->paths[list->count++] = copy;
    return 0;
}

static int visit(const char *path, const struct stat *information, int type, struct FTW *where)
{
    (void)where;

    // Stop collection when part of the selected folder cannot be read
    if (type == FTW_DNR) {
        fprintf(stderr, "Unable to read folder %s.\n", path);
        return 1;
    }
    if (type == FTW_NS) {
        fprintf(stderr, "Unable to inspect %s.\n", path);
        return 1;
    }

    // Collect regular files and skip symbolic links
    if (type == FTW_F && S_ISREG(information->st_mode))
        return add_file(walking, path) < 0 ? 1 : 0;
    return 0;
}

/* A regular file, or every regular file under a folder (symbolic links inside are skipped) */
static int add_path(struct FileList *list, const char *path)
{
    struct stat information;
    if (stat(path, &information) < 0) {
        fprintf(stderr, "Unable to open %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (S_ISREG(information.st_mode))
        return add_file(list, path);
    if (!S_ISDIR(information.st_mode)) {
        fprintf(stderr, "%s is not a file or folder.\n", path);
        return -1;
    }

    walking = list;
    int result = nftw(path, visit, WALK_OPEN_DIRS, FTW_PHYS);
    walking = NULL;
    if (result < 0) {
        fprintf(stderr, "Unable to read folder %s: %s\n", path, strerror(errno));
        return -1;
    }
    return result == 0 ? 0 : -1;
}

static int compare_paths(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

int files_collect(const char *input, struct FileList *list)
{
    memset(list, 0, sizeof(*list));
    too_many = false;

    /* A name that exists is taken literally, even if it contains * or [ */
    int result;
    struct stat information;
    if (stat(input, &information) == 0) {
        result = add_path(list, input);
    } else {
        glob_t matches;
        int status = glob(input, GLOB_TILDE, NULL, &matches);
        if (status == GLOB_NOMATCH) {
            fprintf(stderr, "No file matches %s.\n", input);
            return -1;
        }
        if (status != 0) {
            fprintf(stderr, "Unable to search for %s.\n", input);
            return -1;
        }
        result = 0;
        for (size_t i = 0; i < matches.gl_pathc && result == 0; i++)
            result = add_path(list, matches.gl_pathv[i]);
        globfree(&matches);
    }

    if (too_many)
        fprintf(stderr, "More than %d files; send fewer at a time.\n", FILES_MAX);
    else if (result == 0 && list->count == 0)
        fprintf(stderr, "There are no files in %s.\n", input);
    if (result < 0 || too_many || list->count == 0) {
        files_free(list);
        return -1;
    }

    qsort(list->paths, list->count, sizeof(*list->paths), compare_paths);
    return 0;
}

void files_free(struct FileList *list)
{
    for (size_t i = 0; i < list->count; i++)
        free(list->paths[i]);
    free(list->paths);
    memset(list, 0, sizeof(*list));
}

void files_complete(char *text, size_t capacity, char *note, size_t note_capacity)
{
    if (strpbrk(text, "*?[") != NULL)
        return;     /* already a pattern */

    char pattern[PATH_MAX + 2];
    snprintf(pattern, sizeof(pattern), "%s*", text);
    glob_t matches;
    if (glob(pattern, GLOB_TILDE | GLOB_MARK, NULL, &matches) != 0) {
        snprintf(note, note_capacity, "Nothing matches.");
        return;
    }

    /* Longest start shared by every match */
    size_t common = strlen(matches.gl_pathv[0]);
    for (size_t i = 1; i < matches.gl_pathc; i++) {
        size_t same = 0;
        while (same < common && matches.gl_pathv[i][same] == matches.gl_pathv[0][same])
            same++;
        common = same;
    }
    if (common < capacity) {
        memcpy(text, matches.gl_pathv[0], common);
        text[common] = '\0';
    }

    if (matches.gl_pathc > 1) {
        size_t used = 0;
        for (size_t i = 0; i < matches.gl_pathc && used + 1 < note_capacity; i++) {
            const char *path = matches.gl_pathv[i];
            size_t length = strlen(path);
            /* Show just the name; a folder keeps its trailing slash */
            size_t start = length > 1 ? length - 1 : 0;
            while (start > 0 && path[start - 1] != '/')
                start--;
            const char *name = path + start;
            int written = snprintf(note + used, note_capacity - used, "%s%s",
                                   i == 0 ? "" : (i % 4 == 0 ? "\n" : "    "), name);
            if (written < 0)
                break;
            used += (size_t)written;
            if (i == 15 && matches.gl_pathc > 16) {
                snprintf(note + (used < note_capacity ? used : note_capacity - 1),
                         note_capacity - (used < note_capacity ? used : note_capacity - 1),
                         "\n... and %zu more", matches.gl_pathc - 16);
                break;
            }
        }
    }
    globfree(&matches);
}
