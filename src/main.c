#include "cli.h"
#include "peers.h"
#include "tui.h"
#include "ui.h"
#include "util.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(const char *program)
{
    printf("Usage: %s [--name <nickname>] [--plain]\n\n", program);
    printf("  --name <nickname>   Set this device's nickname (1 to %d letters, digits, '.', '_' or '-').\n"
           "                      It is saved in ~/.dropoff/self.conf.\n", MAX_NICKNAME_LEN);
    printf("  --plain             Use the numbered text menu instead of the full-screen one.\n");
}

int main(int argc, char **argv)
{
    const char *name = NULL;
    bool plain = false;

    /* Line-buffer stdout even when piped (tests, tee) */
    setvbuf(stdout, NULL, _IOLBF, 0);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        }

        if (strcmp(argv[i], "--plain") == 0) {
            plain = true;
            continue;
        }

        /* Accept both "--name bob" and "--name=bob" */
        if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) {
            name = argv[++i];
        } else if (strncmp(argv[i], "--name=", 7) == 0) {
            name = argv[i] + 7;
        } else {
            fprintf(stderr, "Unknown or incomplete option: %s\n\n", argv[i]);
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    if (name != NULL && !util_nickname_is_valid(name)) {
        fprintf(stderr, "Invalid nickname \"%s\". Use 1 to %d letters, digits, '.', '_' or '-'.\n",
                name, MAX_NICKNAME_LEN);
        return EXIT_FAILURE;
    }

    if (util_install_signals() < 0)
        return EXIT_FAILURE;

    struct Peer self;
    if (peers_load_self(name, &self) < 0)
        return EXIT_FAILURE;

    int result;
    if (!plain && ui_start(self.nickname)) {
        result = tui_run(&self);
        ui_stop();
    } else {
        result = cli_run(&self);
    }
    return result == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
