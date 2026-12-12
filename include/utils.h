#ifndef DROPOFF_UTILS_H
#define DROPOFF_UTILS_H

#include <stddef.h>

#define DROPOFF_PORT 45455
#define MAX_FILE_NAME_LEN 256
#define MAX_MSG_LEN 16

enum MessageType {
	OFFER = 1,
	ACCEPT = 2,
	DECLINE = 3,
	SUCCESS = 4,
	ERROR = 5,
	DISCOVER = 6,
	ANNOUNCE = 7,
	FINISH = 8,
	CANCEL = 9
};

// Read a nonempty path, discarding oversized input
int read_path(const char* prompt, char* path, size_t capacity);

// Send all bytes even when the socket accepts only part of a message
int send_bytes(int connection, const void* data, size_t length);

// Send a message type as a single byte
int send_message_type(int connection, enum MessageType type);

// Read and validate a single message type byte
int receive_message_type(int connection, enum MessageType* type);

// Read one message line without consuming bytes from the next message
int receive_line(int connection, char* line, size_t capacity);

#endif // DROPOFF_UTILS_H
