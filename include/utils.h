#ifndef DROPOFF_UTILS_H
#define DROPOFF_UTILS_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// Ports and sizes shared by every module (see docs/protocol.md)
#define DROPOFF_PORT 45455		// TCP port where receivers accept transfers
#define DISCOVERY_PORT 45454	// UDP port for DISCOVER and ANNOUNCE
#define MAX_FILE_NAME_LEN 256
#define MAX_MSG_LEN 16
#define SHA256_LEN 32
#define CHUNK_MAX_LEN 16384		// Largest CHUNK payload in bytes

enum MessageType {
	OFFER = 1,			// Offer a file for transfer
	ACCEPT = 2,			// Accept the offered file
	DECLINE = 3,		// Decline the offered file
	SUCCESS = 4,		// Confirm the file was saved and its checksum verified
	ERROR = 5,			// Report a failure, followed by a reason byte
	DISCOVER = 6,		// Request responses from DropOff devices on the local network
	ANNOUNCE = 7,		// Respond to discovery with device and connection details
	FINISH = 8,			// End file transmission and provide the reference SHA-256 checksum
	CANCEL = 9,			// Request cancellation of the transfer
	CHUNK = 10			// Carry one piece of the file, preceded by its length
};

// Reason byte that follows every ERROR message
enum ErrorReason {
	REASON_HASH_MISMATCH = 1,	// The saved file does not match the sender's SHA-256
	REASON_DISK_FULL = 2,		// The receiver does not have enough free space
	REASON_BAD_REQUEST = 3,		// The sender broke the protocol
	REASON_INTERNAL = 4			// The receiver failed to create, write, or read the file
};

// Read a nonempty path, discarding oversized input
int read_path(const char* prompt, char* path, size_t capacity);

// Send all bytes even when the socket accepts only part of a message
int send_bytes(int connection, const void* data, size_t length);

// Receive exactly the requested number of bytes
int receive_bytes(int connection, void* data, size_t length);

// Send and receive a 32-bit unsigned integer in network byte order
int send_u32(int connection, uint32_t value);
int receive_u32(int connection, uint32_t* value);

// Calculate SHA-256 from the beginning of an open file
int file_sha256(FILE* file, unsigned char digest[SHA256_LEN]);

// Send a message type as a single byte
int send_message_type(int connection, enum MessageType type);

// Read and validate a single message type byte
int receive_message_type(int connection, enum MessageType* type);

// Read one message line without consuming bytes from the next message
int receive_line(int connection, char* line, size_t capacity);

// Send ERROR followed by its reason byte
int send_error(int connection, enum ErrorReason reason);

// Read the reason byte that follows ERROR
int receive_reason(int connection, uint8_t* reason);

// Describe an ERROR reason for the user
const char* error_reason_text(uint8_t reason);

// Fill a buffer with random bytes from the kernel
int random_bytes(void* buffer, size_t length);

#endif // DROPOFF_UTILS_H
