#ifndef DROPOFF_UTILS_H
#define DROPOFF_UTILS_H

#include <stddef.h>
#include <stdio.h>

#define DROPOFF_PORT 45455
#define MAX_FILE_NAME_LEN 256
#define MAX_MSG_LEN 16
#define SHA256_LEN 32

enum MessageType {
	OFFER = 1,			// Offer a file for transfer
	ACCEPT = 2,			// Accept the offered file
	DECLINE = 3,		// Decline the offered file
	SUCCESS = 4,		// Confirm the file was saved and its checksum verified
	ERROR = 5,			// Report a failure while preparing, saving, or verifying the file
	DISCOVER = 6,		// Request responses from DropOff devices on the local network
	ANNOUNCE = 7,		// Respond to discovery with device and connection details
	FINISH = 8,			// End file transmission and provide the reference SHA-256 checksum
	CANCEL = 9			// Request cancellation of the transfer
};

// Read a nonempty path, discarding oversized input
int read_path(const char* prompt, char* path, size_t capacity);

// Send all bytes even when the socket accepts only part of a message
int send_bytes(int connection, const void* data, size_t length);

// Receive exactly the requested number of bytes
int receive_bytes(int connection, void* data, size_t length);

// Calculate SHA-256 from the beginning of an open file
int file_sha256(FILE* file, unsigned char digest[SHA256_LEN]);

// Send a message type as a single byte
int send_message_type(int connection, enum MessageType type);

// Read and validate a single message type byte
int receive_message_type(int connection, enum MessageType* type);

// Read one message line without consuming bytes from the next message
int receive_line(int connection, char* line, size_t capacity);

#endif // DROPOFF_UTILS_H
