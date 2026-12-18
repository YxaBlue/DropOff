#include "tui.h"
#include "cli.h"
#include "discovery.h"
#include "files.h"
#include "peers.h"
#include "receiver.h"
#include "sender.h"
#include "term.h"
#include "ui.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>

#define ITEM_LEN 128
#define ADDRESS_LEN 64

static void format_peer(const struct Peer *peer, char *text, size_t capacity)
{
    char hex[DEVICE_ID_HEX_LEN + 1];
    util_hex_encode(peer->device_id, hex);
    char address[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &peer->address, address, sizeof(address)) == NULL)
        strcpy(address, "?");
    snprintf(text, capacity, "%-20s %15s:%-5u  %.8s", peer->nickname, address,
             (unsigned)peer->port, hex);
}

/* Search the network and let the user pick a device. Returns 0 with chosen filled in. */
static int choose_found(const char *title, const char *note, struct Peer *chosen)
{
    while (true) {
        ui_busy(title, "Looking for DropOff devices on this network (about 2 seconds)...");
        struct Peer found[MAX_PEERS];
        int count = discovery_find(found, MAX_PEERS);
        if (count < 0)
            count = 0;

        char text[MAX_PEERS][ITEM_LEN];
        const char *items[MAX_PEERS + 1];
        for (int i = 0; i < count; i++) {
            format_peer(&found[i], text[i], sizeof(text[i]));
            items[i] = text[i];
        }
        items[count] = "Search again";

        int selected = 0;
        int key;
        int choice = ui_menu(title,
                             count > 0 ? note
                                       : "No devices found. Make sure DropOff is running on the "
                                         "other device and that it is on the same network.",
                             items, count + 1, &selected, NULL, &key, NULL, false);
        if (choice < 0)
            return -1;
        if (choice < count) {
            *chosen = found[choice];
            return 0;
        }
    }
}

static int type_address(struct Peer *target)
{
    static char text[ADDRESS_LEN];
    const char *note = "For example 192.168.1.42, or \"192.168.1.42 45455\" for another port.";
    while (true) {
        if (ui_text("Send a file", note, "IP address:", text, sizeof(text), NULL) != 0 ||
            text[0] == '\0')
            return -1;
        char copy[ADDRESS_LEN];
        snprintf(copy, sizeof(copy), "%s", text);   /* parsing cuts the text up */
        if (cli_parse_target(copy, target) == 0) {
            /* Show the address instead of the placeholder name "manual" */
            inet_ntop(AF_INET, &target->address, target->nickname, sizeof(target->nickname));
            return 0;
        }
        note = "That address doesn't work; the reason is under Activity. Try again.";
    }
}

static void send_to(struct Peer *target, bool paired)
{
    static char path[PATH_BUF_LEN];     /* remembered for the next send */
    char title[128];
    snprintf(title, sizeof(title), "Send to %s", target->nickname);
    const char *note = "A file, a folder (every file inside is sent) or a pattern such as "
                       "~/pics/*.jpg.";

    struct FileList files;
    while (true) {
        if (ui_text(title, note, "File to send:", path, sizeof(path), files_complete) != 0 ||
            path[0] == '\0')
            return;
        if (files_collect(path, &files) == 0)
            break;
        note = "Nothing to send there; the reason is under Activity. Try again.";
    }

    char busy[256];
    snprintf(busy, sizeof(busy), "Sending %zu file%s to %s. Press Ctrl+C to cancel.",
             files.count, files.count == 1 ? "" : "s", target->nickname);
    ui_busy(title, busy);
    sender_send_files(target, paired, files.paths, files.count);
    files_free(&files);
}

static void action_send(void)
{
    int selected = 0;
    while (true) {
        struct Peer book[MAX_PEERS];
        int count = peers_load(book, MAX_PEERS);
        if (count < 0)
            count = 0;

        char text[MAX_PEERS][ITEM_LEN];
        const char *items[MAX_PEERS + 2];
        for (int i = 0; i < count; i++) {
            format_peer(&book[i], text[i], sizeof(text[i]));
            items[i] = text[i];
        }
        items[count] = "Search the network...";
        items[count + 1] = "Type an IP address...";

        int key;
        int choice = ui_menu("Send a file",
                             count > 0 ? "Choose who to send to."
                                       : "No paired devices yet. Search the network or type an address.",
                             items, count + 2, &selected, NULL, &key, NULL, false);
        if (choice < 0)
            return;

        struct Peer target;
        if (choice < count) {
            send_to(&book[choice], true);
            return;
        }
        if (choice == count) {
            if (choose_found("Send a file", "Choose who to send to.", &target) == 0) {
                send_to(&target, false);
                return;
            }
            continue;
        }
        if (type_address(&target) == 0) {
            send_to(&target, false);
            return;
        }
    }
}

static void action_discover(const struct Peer *self)
{
    struct Peer chosen;
    if (choose_found("Discover devices",
                     "Choose a device to pair with. Paired devices are saved for next time.",
                     &chosen) < 0)
        return;
    ui_busy("Discover devices", "Pairing...");
    sender_pair(self, &chosen);
}

static void action_paired(const struct Peer *self)
{
    int selected = 0;
    while (true) {
        struct Peer book[MAX_PEERS];
        int count = peers_load(book, MAX_PEERS);
        if (count < 0)
            count = 0;

        char text[MAX_PEERS][ITEM_LEN];
        const char *items[MAX_PEERS];
        for (int i = 0; i < count; i++) {
            format_peer(&book[i], text[i], sizeof(text[i]));
            items[i] = text[i];
        }

        int key;
        int choice = ui_menu("Paired devices",
                             count > 0 ? "Enter sends a file to the device."
                                       : "No paired devices yet. Press d to find one.",
                             items, count, &selected, "rd", &key, "r remove   d discover   Esc back", false);
        if (choice < 0)
            return;
        if (key == 'd') {
            action_discover(self);
            continue;
        }
        if (count == 0)
            continue;

        if (key == 'r') {
            char question[128];
            snprintf(question, sizeof(question), "Remove %s from paired devices?",
                     book[choice].nickname);
            if (ui_confirm("Paired devices", question) && peers_remove(book[choice].device_id) == 0)
                printf("Removed %s.\n", book[choice].nickname);
            continue;
        }
        send_to(&book[choice], true);
        return;
    }
}

int tui_run(const struct Peer *self)
{
    char status[96];
    bool receiving = receiver_start(self) == 0;
    if (receiving)
        snprintf(status, sizeof(status), "receiving on port %d", DROPOFF_PORT);
    else
        snprintf(status, sizeof(status), "not receiving");
    ui_set_status(status, receiving);

    char directory[PATH_BUF_LEN] = "~/DropOff";
    util_receive_dir(directory, sizeof(directory));
    char note[PATH_BUF_LEN + 128];
    snprintf(note, sizeof(note), "Incoming files pop up here on their own and are saved to %s.",
             directory);

    const char *items[] = { "Send a file", "Discover devices", "Paired devices", "Quit" };
    int selected = 0;
    while (true) {
        int key;
        int choice = ui_menu("What would you like to do?", note, items, 4, &selected, "sdpq",
                             &key, "s send   d discover   p paired   q quit", true);
        if (choice == UI_QUIT)
            break;
        if (choice == UI_BACK) {
            if (ui_confirm("Quit", "Quit DropOff? Files can't be received after that."))
                break;
            continue;
        }
        if (key == 's' || (key == KEY_ENTER && choice == 0))
            action_send();
        else if (key == 'd' || (key == KEY_ENTER && choice == 1))
            action_discover(self);
        else if (key == 'p' || (key == KEY_ENTER && choice == 2))
            action_paired(self);
        else
            break;
    }

    ui_busy("Quitting", "Stopping. Running transfers finish first; Ctrl+C cancels them.");
    receiver_stop();
    return 0;
}
