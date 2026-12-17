#include "cli.h"
#include "discovery.h"
#include "files.h"
#include "input.h"
#include "peers.h"
#include "receiver.h"
#include "sender.h"
#include "ui.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define INPUT_LEN 128

static void print_menu(void);
static int read_choice(void);
static int read_input(const char *prompt, char *line, size_t capacity);
static void print_peers(const struct Peer *peers, int count);
static int parse_number(const char *text, int low, int high);
static int parse_manual_target(char *text, struct Peer *target);
static int ask_manual_target(struct Peer *target);
static int pick_from_list(const struct Peer *peers, int count, const char *prompt, struct Peer *chosen);
static int choose_target(struct Peer *target, bool *paired);
static void action_send(void);
static void action_receive(const struct Peer *self);
static void action_discover(const struct Peer* self);
static void action_pairing(const struct Peer* self);
static void pair_peer(const struct Peer* self, const struct Peer* peer);

int cli_run(const struct Peer *self)
{
    /* Sending still works if receiving can't start */
    receiver_start(self);
    printf("\n");

    int choice;
    while (true) {
        print_menu();
        choice = read_choice();
        if (choice <= 0)
            break;      /* 0 is Exit, -1 is the end of input */

        switch (choice) {
            case 1:
                action_send();
                break;
            case 2:
                action_receive(self);
                break;
            case 3:
                action_discover(self);
                break;
            case 4:
                action_pairing(self);
                break;
        }
        printf("\n");
    }

    receiver_stop();
    return choice == 0 ? 0 : -1;
}

static void print_menu(void)
{
    ui_refresh();
    printf("DropOff v0.1.0\n\n");
    printf("What would you like to do?\n\n");
    printf("  (1) Send a file\n");
    printf("  (2) Wait for files\n");
    printf("  (3) Discover devices\n");
    printf("  (4) Paired devices\n");
    printf("  (0) Exit\n\n");
}

/* Read a line; returns 0, or -1 when input ends. An oversized line is reported and read again. */
static int read_input(const char *prompt, char *line, size_t capacity)
{
    while (true) {
        int result = input_read_line(prompt, line, capacity, -1, NO_CANCEL);
        if (result == INPUT_OK)
            return 0;
        if (result != INPUT_TOO_LONG)
            return -1;
        printf("Input is too long.\n");
    }
}

/* Convert text to a whole number from low to high, or return -1 */
static int parse_number(const char *text, int low, int high)
{
    char *end;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (end == text || errno != 0)
        return -1;
    while (*end == ' ' || *end == '\t')
        end++;
    if (*end != '\0' || value < low || value > high)
        return -1;
    return (int)value;
}

/* Returns 0 through 4, or -1 when input ends */
static int read_choice(void)
{
    char line[INPUT_LEN];
    while (true) {
        if (read_input("> ", line, sizeof(line)) < 0)
            return -1;

        int choice = parse_number(line, 0, 4);
        if (choice >= 0)
            return choice;
        printf("Invalid input. Enter a number from 0 to 4.\n");
    }
}

/* Print a numbered list with the device ID prefix, marking nicknames that appear twice */
static void print_peers(const struct Peer *peers, int count)
{
    for (int i = 0; i < count; i++) {
        char hex[DEVICE_ID_HEX_LEN + 1];
        util_hex_encode(peers[i].device_id, hex);

        bool duplicate = false;
        for (int j = 0; j < count; j++) {
            if (j != i && strcmp(peers[i].nickname, peers[j].nickname) == 0)
                duplicate = true;
        }

        char address[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &peers[i].address, address, sizeof(address)) == NULL)
            strcpy(address, "?");
        printf("  (%d) %s [%.8s]  %s:%u%s\n", i + 1, peers[i].nickname, hex, address,
               (unsigned)peers[i].port, duplicate ? "  (same name as another device)" : "");
    }
}

/* Ask for a number from the list. Returns 1 if chosen, 0 if the user pressed Enter. */
static int pick_from_list(const struct Peer *peers, int count, const char *prompt,
                          struct Peer *chosen)
{
    while (true) {
        char line[INPUT_LEN];
        if (read_input(prompt, line, sizeof(line)) < 0 || line[0] == '\0')
            return 0;

        int number = parse_number(line, 1, count);
        if (number > 0) {
            *chosen = peers[number - 1];
            return 1;
        }
        printf("Choose a number from 1 to %d.\n", count);
    }
}

/* Parse "<ip> [port]" into a target; prints the reason when it is not valid */
static int parse_manual_target(char *text, struct Peer *target)
{
    char *address_text = strtok(text, " \t");
    char *port_text = strtok(NULL, " \t");
    if (address_text == NULL || strtok(NULL, " \t") != NULL) {
        printf("Usage: connect <ip> [port]\n");
        return -1;
    }

    memset(target, 0, sizeof(*target));
    if (inet_pton(AF_INET, address_text, &target->address) != 1) {
        printf("\"%s\" is not a valid IPv4 address.\n", address_text);
        return -1;
    }

    int port = DROPOFF_PORT;
    if (port_text != NULL) {
        port = parse_number(port_text, 1, 65535);
        if (port < 0) {
            printf("The port must be a number from 1 to 65535.\n");
            return -1;
        }
    }

    target->port = (uint16_t)port;
    return util_copy_text(target->nickname, sizeof(target->nickname), "manual");
}

/* Ask for an IP address and port when discovery is unavailable */
static int ask_manual_target(struct Peer *target)
{
    while (true) {
        char line[INPUT_LEN];
        if (read_input("IP address and optional port (for example 192.168.1.42 45455): ", line,
                       sizeof(line)) < 0 || line[0] == '\0')
            return -1;
        if (parse_manual_target(line, target) == 0)
            return 0;
    }
}

/* Choose where to send: a paired device, a discovered one, or a typed address.
 * Returns 0 with the target filled in, or -1 if the user cancelled. */
static int choose_target(struct Peer *target, bool *paired)
{
    struct Peer book[MAX_PEERS];
    int book_count = peers_load(book, MAX_PEERS);
    if (book_count < 0)
        book_count = 0;

    while (true) {
        printf("\nSend to:\n");
        if (book_count > 0) {
            printf("Paired devices:\n");
            print_peers(book, book_count);
        } else {
            printf("  No paired devices yet.\n");
        }
        printf("  (d) Discover nearby devices\n  (m) Enter an IP address\n\n");

        char line[INPUT_LEN];
        if (read_input("Enter a number, d, m, or press Enter to cancel: ", line, sizeof(line)) < 0 ||
            line[0] == '\0')
            return -1;

        if (strcmp(line, "d") == 0) {
            struct Peer found[MAX_PEERS];
            printf("Searching for devices for about 2 seconds...\n");
            fflush(stdout);
            int count = discovery_find(found, MAX_PEERS);
            if (count <= 0) {
                printf("No devices found.\n");
                continue;
            }
            print_peers(found, count);
            if (pick_from_list(found, count, "Enter a number, or press Enter to go back: ", target)) {
                *paired = false;
                return 0;
            }
            continue;
        }

        /* "m" asks for the address; "connect <ip> [port]" does the same in one line */
        if (strcmp(line, "m") == 0) {
            if (ask_manual_target(target) == 0) {
                *paired = false;
                return 0;
            }
            continue;
        }
        if (strncmp(line, "connect ", 8) == 0) {
            if (parse_manual_target(line + 8, target) == 0) {
                *paired = false;
                return 0;
            }
            continue;
        }

        int number = parse_number(line, 1, book_count);
        if (number > 0) {
            *target = book[number - 1];
            *paired = true;
            return 0;
        }
        printf("Invalid choice.\n");
    }
}

static void action_send(void)
{
    struct Peer target;
    bool paired = false;
    if (choose_target(&target, &paired) < 0)
        return;

    char input[PATH_BUF_LEN];
    if (read_input("File, folder or pattern (e.g. ~/pics/*.jpg) to send: ", input,
                   sizeof(input)) < 0 || input[0] == '\0') {
        printf("No file selected.\n");
        return;
    }

    struct FileList files;
    if (files_collect(input, &files) < 0)
        return;
    sender_send_files(&target, paired, files.paths, files.count);
    files_free(&files);
}

static void action_receive(const struct Peer *self)
{
    receiver_wait(self);
}

// Notify the receiver before saving a discovered device
static void pair_peer(const struct Peer* self, const struct Peer* peer)
{
    net_set_timeout(TIMEOUT_IO_MS);
    int fd = net_connect(&peer->address, peer->port, TIMEOUT_CONNECT_MS);
    if (fd < 0) {
        fprintf(stderr, "Unable to connect to %s for pairing: %s.\n", peer->nickname,
                net_error_text(fd));
        return;
    }

    // Wait until the receiver has displayed the pairing notification
    int result = proto_send_pair(fd, self->nickname);
    enum MessageType response;
    if (result == 0)
        result = proto_recv_type(fd, &response);
    close(fd);
    if (result != 0) {
        fprintf(stderr, "Unable to notify %s about pairing: %s.\n", peer->nickname,
                net_error_text(result));
        return;
    }
    if (response != SUCCESS) {
        fprintf(stderr, "%s did not acknowledge the pairing notification.\n", peer->nickname);
        return;
    }

    // Remember the receiver after it acknowledges the notification
    if (peers_add(peer) == 0)
        printf("Paired with %s.\n", peer->nickname);
}

static void action_discover(const struct Peer* self)
{
    struct Peer found[MAX_PEERS];
    printf("Searching for devices for about 2 seconds...\n");
    fflush(stdout);

    int count = discovery_find(found, MAX_PEERS);
    if (count < 0)
        return;
    if (count == 0) {
        printf("No devices found. Make sure DropOff is running on the other device and that it is on the same network.\n");
        return;
    }

    printf("\nDevices found:\n");
    print_peers(found, count);
    printf("\n");

    struct Peer chosen;
    if (pick_from_list(found, count, "Enter a number to pair with a device, or press Enter to go back: ",
                       &chosen))
        pair_peer(self, &chosen);
}

static void action_pairing(const struct Peer* self)
{
    while (true) {
        struct Peer book[MAX_PEERS];
        int count = peers_load(book, MAX_PEERS);
        if (count < 0)
            return;

        printf("\nPaired devices:\n");
        if (count == 0)
            printf("  None yet.\n");
        else
            print_peers(book, count);
        printf("\n  (d) Discover and pair a device\n  (r) Remove a pairing\n\n");

        char line[INPUT_LEN];
        if (read_input("Enter d, r, or press Enter to go back: ", line, sizeof(line)) < 0 ||
            line[0] == '\0')
            return;

        if (strcmp(line, "d") == 0) {
            action_discover(self);
        } else if (strcmp(line, "r") == 0) {
            struct Peer chosen;
            if (count == 0) {
                printf("There is nothing to remove.\n");
            } else if (pick_from_list(book, count, "Number to remove, or press Enter to go back: ",
                                      &chosen)) {
                if (peers_remove(chosen.device_id) == 0)
                    printf("Removed %s.\n", chosen.nickname);
                else
                    printf("Unable to remove %s.\n", chosen.nickname);
            }
        } else {
            printf("Invalid choice.\n");
        }
    }
}
