#include "discovery.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define DISCOVERY_WINDOW_MS 2000    /* How long the sender collects ANNOUNCE replies */
#define DISCOVERY_RESEND_MS 700     /* Send DISCOVER a second time in case the first was lost */
#define RESPONDER_POLL_MS 200       /* How often the responder checks whether to stop */

/* State of the background responder (one at a time) */
static pthread_t responder_thread;
static int responder_socket = -1;
static struct Peer responder_self;
static atomic_bool responder_stop_requested;
static bool responder_running = false;

static int send_discover(int sock, uint32_t discovery_id);
static int send_datagram(int sock, const unsigned char *message, size_t length,
                         struct in_addr address);
static int add_peer(struct Peer *peers, int count, int capacity, const struct Peer *found);
static void *respond_to_discover(void *unused);

/* Every device answers its own DISCOVER; leave it out */
static bool is_self(const struct Peer *found)
{
    return responder_running &&
           memcmp(found->device_id, responder_self.device_id, DEVICE_ID_LEN) == 0;
}

int discovery_find(struct Peer *peers, int capacity)
{
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        perror("Unable to create discovery socket");
        return -1;
    }

    int enable = 1;
    if (setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &enable, sizeof(enable)) < 0) {
        perror("Unable to enable broadcast");
        close(sock);
        return -1;
    }

    // Share the discovery port with a local receiver during testing
    if (setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable)) < 0) {
        perror("Unable to share the discovery port");
        close(sock);
        return -1;
    }

    // Receive discovery replies on the same fixed port as discovery requests
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(DISCOVERY_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY)
    };
    if (bind(sock, (struct sockaddr *)&address, sizeof(address)) < 0) {
        perror("Unable to bind the discovery search to port 45454");
        close(sock);
        return -1;
    }

    /* A random ID lets the sender ignore replies to someone else's search */
    uint32_t discovery_id;
    if (util_random_bytes(&discovery_id, sizeof(discovery_id)) < 0) {
        close(sock);
        return -1;
    }

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    if (send_discover(sock, discovery_id) < 0) {
        fprintf(stderr, "Unable to send the discovery request on any network.\n");
        close(sock);
        return -1;
    }

    bool resent = false;
    int count = 0;
    long elapsed;
    while ((elapsed = util_elapsed_ms(&start)) < DISCOVERY_WINDOW_MS) {
        /* UDP can lose a datagram, so ask once more; duplicate replies are filtered out */
        if (!resent && elapsed >= DISCOVERY_RESEND_MS) {
            send_discover(sock, discovery_id);
            resent = true;
        }

        long next = resent ? DISCOVERY_WINDOW_MS : DISCOVERY_RESEND_MS;
        struct pollfd waiting = { .fd = sock, .events = POLLIN };
        int ready = poll(&waiting, 1, (int)(next - elapsed));
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            perror("Unable to wait for replies");
            break;
        }
        if (ready == 0)
            continue;

        unsigned char datagram[ANNOUNCE_MAX_LEN + 8];
        struct sockaddr_in source;
        socklen_t source_length = sizeof(source);
        ssize_t length = recvfrom(sock, datagram, sizeof(datagram), 0,
                                  (struct sockaddr *)&source, &source_length);
        if (length < 0) {
            if (errno != EINTR && errno != ECONNREFUSED)
                perror("Unable to read reply");
            continue;
        }

        struct Peer found;
        if (proto_parse_announce(datagram, (size_t)length, discovery_id, &found) == 0 &&
            !is_self(&found)) {
            /* The reply's source address is the one the sender can actually reach */
            found.address = source.sin_addr;
            count = add_peer(peers, count, capacity, &found);
        }
    }

    close(sock);
    return count;
}

int discovery_rediscover(const struct Peer *paired, struct Peer *found)
{
    struct Peer peers[MAX_PEERS];
    int count = discovery_find(peers, MAX_PEERS);
    if (count < 0)
        return -1;

    for (int i = 0; i < count; i++) {
        if (memcmp(peers[i].device_id, paired->device_id, DEVICE_ID_LEN) == 0) {
            *found = peers[i];
            return 0;
        }
    }

    return -1;
}

/* Send one datagram to the discovery port of an address; returns 0 on success */
static int send_datagram(int sock, const unsigned char *message, size_t length,
                         struct in_addr address)
{
    struct sockaddr_in target = {
        .sin_family = AF_INET,
        .sin_port = htons(DISCOVERY_PORT),
        .sin_addr = address
    };

    return sendto(sock, message, length, 0, (struct sockaddr *)&target, sizeof(target)) ==
           (ssize_t)length ? 0 : -1;
}

/* Send DISCOVER to the limited broadcast, every interface broadcast address, and localhost.
 * Returns 0 if at least one send worked; some targets can fail (for example no default route). */
static int send_discover(int sock, uint32_t discovery_id)
{
    unsigned char message[DISCOVER_LEN];
    proto_pack_discover(message, discovery_id);

    int sent = 0;
    struct in_addr address;

    /* Limited broadcast only leaves through the default route */
    address.s_addr = htonl(INADDR_BROADCAST);
    sent += send_datagram(sock, message, sizeof(message), address) == 0;

    // Broadcast on loopback so a local receiver also gets the search when sharing the port
    address.s_addr = inet_addr("127.255.255.255");
    sent += send_datagram(sock, message, sizeof(message), address) == 0;

    /* The broadcast address of each interface that is up, such as 192.168.1.255 */
    struct ifaddrs *interfaces;
    if (getifaddrs(&interfaces) < 0) {
        perror("Unable to list network interfaces");
        return sent > 0 ? 0 : -1;
    }
    for (struct ifaddrs *entry = interfaces; entry != NULL; entry = entry->ifa_next) {
        if (entry->ifa_addr == NULL || entry->ifa_addr->sa_family != AF_INET ||
            entry->ifa_broadaddr == NULL)
            continue;
        if (!(entry->ifa_flags & IFF_UP) || !(entry->ifa_flags & IFF_BROADCAST))
            continue;

        address = ((struct sockaddr_in *)entry->ifa_broadaddr)->sin_addr;
        sent += send_datagram(sock, message, sizeof(message), address) == 0;
    }
    freeifaddrs(interfaces);

    return sent > 0 ? 0 : -1;
}

/* Add a peer unless its device ID is already listed; returns the new count */
static int add_peer(struct Peer *peers, int count, int capacity, const struct Peer *found)
{
    for (int i = 0; i < count; i++) {
        if (memcmp(peers[i].device_id, found->device_id, DEVICE_ID_LEN) == 0)
            return count;
    }

    if (count >= capacity)
        return count;

    peers[count] = *found;
    return count + 1;
}

int discovery_responder_start(const struct Peer *self)
{
    if (responder_running)
        return 0;

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        perror("Unable to create responder socket");
        return -1;
    }

    /* Let two DropOff instances on one machine share the port while testing */
    int reuse = 1;
    if (setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        perror("Unable to share the discovery port");
        close(sock);
        return -1;
    }

    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(DISCOVERY_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY)
    };
    if (bind(sock, (struct sockaddr *)&address, sizeof(address)) < 0) {
        perror("Unable to listen for discovery requests");
        close(sock);
        return -1;
    }

    responder_socket = sock;
    responder_self = *self;
    atomic_store(&responder_stop_requested, false);
    if (util_start_thread(respond_to_discover, NULL, false, &responder_thread) < 0) {
        close(sock);
        responder_socket = -1;
        return -1;
    }

    responder_running = true;
    return 0;
}

void discovery_responder_stop(void)
{
    if (!responder_running)
        return;

    atomic_store(&responder_stop_requested, true);
    pthread_join(responder_thread, NULL);
    close(responder_socket);
    responder_socket = -1;
    responder_running = false;
}

/* Answer every valid DISCOVER with a unicast ANNOUNCE until asked to stop */
static void *respond_to_discover(void *unused)
{
    (void)unused;

    while (!atomic_load(&responder_stop_requested)) {
        struct pollfd waiting = { .fd = responder_socket, .events = POLLIN };
        if (poll(&waiting, 1, RESPONDER_POLL_MS) <= 0)
            continue;

        unsigned char request[64];
        struct sockaddr_in source;
        socklen_t source_length = sizeof(source);
        ssize_t length = recvfrom(responder_socket, request, sizeof(request), 0,
                                  (struct sockaddr *)&source, &source_length);
        uint32_t discovery_id;
        if (length < 0 || proto_parse_discover(request, (size_t)length, &discovery_id) < 0)
            continue;

        unsigned char reply[ANNOUNCE_MAX_LEN];
        int reply_length = proto_pack_announce(reply, sizeof(reply), discovery_id, &responder_self);
        if (reply_length < 0)
            continue;

        if (sendto(responder_socket, reply, (size_t)reply_length, 0,
                   (struct sockaddr *)&source, source_length) != reply_length)
            perror("Unable to send discovery reply");
    }

    return NULL;
}
