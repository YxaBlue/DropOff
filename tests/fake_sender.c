/* A sender that breaks the DropOff protocol on purpose, for tests/failure_tests.sh.
 *
 * It writes every message byte by byte from docs/protocol.md instead of using src/proto.c,
 * so the tests also check the wire format. It connects to 127.0.0.1:45455 and prints each
 * message the receiver sends back as one line: "reply ACCEPT", "reply ERROR 2",
 * "reply CLOSED", and so on.
 *
 * Usage: fake_sender <scenario> [arguments]
 *   offer <name> <size>      send only an OFFER
 *   early-chunk              send a CHUNK before any OFFER
 *   send <name> <file>       a correct transfer of <file>, offered as <name>
 *   bad-hash <name> <file>   send <file>, then a wrong SHA-256 in FINISH
 *   long-chunk <name>        offer 100 bytes, then send a 200-byte CHUNK
 *   cancel <name>            send one chunk of a larger file, then CANCEL
 *   drop <name>              send one chunk, then close with a TCP reset
 *   stall <name>             send one chunk, then go silent until the receiver gives up
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define PORT 45455
#define CHUNK_MAX_LEN 16384
#define SHA256_LEN 32
#define TRANSFER_ID 0x0BADF00Du
#define PARTIAL_SIZE 100000         /* Offered size when only one chunk is sent */
#define REPLY_TIMEOUT_S 30          /* Longer than the receiver's 15 s I/O timeout */

enum {
    OFFER = 1, ACCEPT = 2, DECLINE = 3, SUCCESS = 4, ERROR = 5,
    FINISH = 8, CANCEL = 9, CHUNK = 10
};

static int fd = -1;

static void fail(const char *what)
{
    perror(what);
    exit(2);
}

static void send_bytes(const void *data, size_t length)
{
    const unsigned char *next = data;
    while (length > 0) {
        ssize_t sent = send(fd, next, length, MSG_NOSIGNAL);
        if (sent <= 0)
            fail("send");
        next += sent;
        length -= (size_t)sent;
    }
}

static void send_u8(uint8_t value)
{
    send_bytes(&value, 1);
}

static void send_u32(uint32_t value)
{
    uint32_t network = htonl(value);
    send_bytes(&network, 4);
}

static void send_offer(const char *name, unsigned long long size)
{
    char lines[512];
    int length = snprintf(lines, sizeof(lines), "%s\n%llu\n", name, size);
    if (length < 0 || (size_t)length >= sizeof(lines)) {
        fprintf(stderr, "Name too long\n");
        exit(2);
    }
    send_u8(OFFER);
    send_u32(TRANSFER_ID);
    send_bytes(lines, (size_t)length);
}

static void send_chunk(const unsigned char *data, uint32_t length)
{
    send_u8(CHUNK);
    send_u32(length);
    send_bytes(data, length);
}

/* Send data as CHUNK messages of at most CHUNK_MAX_LEN bytes */
static void send_chunks(const unsigned char *data, size_t length)
{
    for (size_t done = 0; done < length;) {
        size_t piece = length - done < CHUNK_MAX_LEN ? length - done : CHUNK_MAX_LEN;
        send_chunk(data + done, (uint32_t)piece);
        done += piece;
    }
}

static void send_finish(const unsigned char digest[SHA256_LEN])
{
    send_u8(FINISH);
    send_bytes(digest, SHA256_LEN);
}

/* Read and print the receiver's next message. Returns its type, or 0 if the connection ended. */
static int print_reply(void)
{
    unsigned char type;
    if (recv(fd, &type, 1, 0) != 1) {
        printf("reply CLOSED\n");
        return 0;
    }

    switch (type) {
        case ACCEPT:
            printf("reply ACCEPT\n");
            break;
        case DECLINE:
            printf("reply DECLINE\n");
            break;
        case SUCCESS:
            printf("reply SUCCESS\n");
            break;
        case CANCEL:
            printf("reply CANCEL\n");
            break;
        case ERROR: {
            unsigned char reason = 0;
            if (recv(fd, &reason, 1, 0) != 1)
                printf("reply ERROR without a reason\n");
            else
                printf("reply ERROR %u\n", reason);
            break;
        }
        default:
            printf("reply UNKNOWN %u\n", type);
    }
    return type;
}

/* Offer a file and stop unless the receiver accepts it */
static void offer_accepted(const char *name, unsigned long long size)
{
    send_offer(name, size);
    if (print_reply() != ACCEPT)
        exit(1);
}

/* Read a whole file into memory (test files are small) */
static unsigned char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL)
        fail(path);
    if (fseek(file, 0, SEEK_END) != 0)
        fail("fseek");
    long size = ftell(file);
    if (size < 0)
        fail("ftell");
    rewind(file);

    unsigned char *data = malloc(size > 0 ? (size_t)size : 1);
    if (data == NULL)
        fail("malloc");
    if (fread(data, 1, (size_t)size, file) != (size_t)size)
        fail("fread");
    fclose(file);
    *length = (size_t)size;
    return data;
}

static void sha256(const unsigned char *data, size_t length, unsigned char digest[SHA256_LEN])
{
    if (EVP_Digest(data, length, digest, NULL, EVP_sha256(), NULL) != 1) {
        fprintf(stderr, "SHA-256 failed\n");
        exit(2);
    }
}

/* send and bad-hash: the whole file, then FINISH with the right or a wrong digest */
static void send_file(const char *name, const char *path, int corrupt_hash)
{
    size_t length;
    unsigned char *data = read_file(path, &length);
    unsigned char digest[SHA256_LEN];
    sha256(data, length, digest);
    if (corrupt_hash)
        digest[0] ^= 0xFF;

    offer_accepted(name, length);
    send_chunks(data, length);
    send_finish(digest);
    print_reply();
    free(data);
}

/* cancel, drop and stall: offer PARTIAL_SIZE bytes but send only the first chunk */
static void send_first_chunk(const char *name)
{
    static unsigned char data[CHUNK_MAX_LEN];
    for (size_t i = 0; i < sizeof(data); i++)
        data[i] = (unsigned char)(i * 31);

    offer_accepted(name, PARTIAL_SIZE);
    send_chunk(data, sizeof(data));
}

static void usage(void)
{
    fprintf(stderr, "Usage: fake_sender offer <name> <size> | early-chunk | send <name> <file> |\n"
                    "       bad-hash <name> <file> | long-chunk <name> | cancel <name> |\n"
                    "       drop <name> | stall <name>\n");
    exit(2);
}

int main(int argc, char **argv)
{
    if (argc < 2)
        usage();
    const char *scenario = argv[1];

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        fail("socket");
    struct timeval timeout = { .tv_sec = REPLY_TIMEOUT_S };
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0)
        fail("setsockopt");
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(PORT),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK)
    };
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0)
        fail("connect");

    if (strcmp(scenario, "offer") == 0 && argc == 4) {
        send_offer(argv[2], strtoull(argv[3], NULL, 10));
        print_reply();
    } else if (strcmp(scenario, "early-chunk") == 0 && argc == 2) {
        unsigned char byte = 0;
        send_chunk(&byte, 1);
        print_reply();
    } else if (strcmp(scenario, "send") == 0 && argc == 4) {
        send_file(argv[2], argv[3], 0);
    } else if (strcmp(scenario, "bad-hash") == 0 && argc == 4) {
        send_file(argv[2], argv[3], 1);
    } else if (strcmp(scenario, "long-chunk") == 0 && argc == 3) {
        static unsigned char data[200];
        offer_accepted(argv[2], 100);
        send_chunk(data, sizeof(data));
        print_reply();
    } else if (strcmp(scenario, "cancel") == 0 && argc == 3) {
        send_first_chunk(argv[2]);
        send_u8(CANCEL);
        send_u32(TRANSFER_ID);
        print_reply();
    } else if (strcmp(scenario, "drop") == 0 && argc == 3) {
        send_first_chunk(argv[2]);
        usleep(200 * 1000);
        /* A zero linger time makes close() send a reset, like a crashed sender */
        struct linger reset = { .l_onoff = 1, .l_linger = 0 };
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
        printf("dropped\n");
    } else if (strcmp(scenario, "stall") == 0 && argc == 3) {
        send_first_chunk(argv[2]);
        print_reply();
    } else {
        usage();
    }

    close(fd);
    return 0;
}
