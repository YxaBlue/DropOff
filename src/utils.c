#include "utils.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <openssl/evp.h>
#include <sys/socket.h>
#include <arpa/inet.h>

// Read a nonempty path, discarding oversized input
int read_path(const char* prompt, char* path, size_t capacity) {
	// Display the prompt before waiting for the user to enter a path
	printf("%s", prompt);
	fflush(stdout);

	// Get path from user
	if (fgets(path, capacity, stdin) == NULL) {
		if (ferror(stdin)) perror("Unable to read path");
		return 0;
	}

	// Remove newline character
	char* newline = strchr(path, '\n');
	if (newline != NULL) {
		*newline = '\0';
	} else if (!feof(stdin)) {
		int ch;
		while ((ch = getchar()) != '\n' && ch != EOF);

		// Report an error while discarding oversized input
		if (ferror(stdin)) {
			perror("Unable to read path");
			return 0;
		}

		// Reject a path that exceeds the buffer capacity
		fprintf(stderr, "Path is too long.\n");
		return 0;
	}

	// Reject an empty path
	if (path[0] == '\0') {
		fprintf(stderr, "Path cannot be empty.\n");
		return 0;
	}

	// Tell the caller that the entered path passed the input checks
	return 1;
}

// Send all bytes even when the socket accepts only part of a message
int send_bytes(int connection, const void* data, size_t length) {
	// Keep sending until every byte has been delivered to the socket
	const unsigned char* bytes = data;
	size_t offset = 0;
	while (offset < length) {
		ssize_t sent = send(connection, bytes + offset, length - offset, MSG_NOSIGNAL);

		// Retry the send if a signal interrupts it
		if (sent < 0 && errno == EINTR)
			continue;

		// Report a socket error and stop sending
		if (sent < 0) {
			perror("Unable to send data");
			return 0;
		}

		// Stop if the socket makes no progress
		if (sent == 0) {
			fprintf(stderr, "Unable to send data: no bytes were sent.\n");
			return 0;
		}

		// Advance past the bytes already sent
		offset += (size_t)sent;
	}

	// Tell the caller that every byte was sent
	return 1;
}

// Receive exactly the requested number of bytes
int receive_bytes(int connection, void* data, size_t length) {
	unsigned char* bytes = data;
	size_t offset = 0;
	while (offset < length) {
		// Read the bytes still needed to fill the buffer
		ssize_t count = recv(connection, bytes + offset, length - offset, 0);

		// Retry the read if a signal interrupts it
		if (count < 0 && errno == EINTR)
			continue;

		// Report a socket error and stop reading
		if (count < 0) {
			perror("Unable to receive data");
			return 0;
		}

		// Reject a connection that ends before all expected bytes arrive
		if (count == 0) {
			fprintf(stderr, "Connection ended before all expected bytes arrived.\n");
			return 0;
		}

		// Advance past the bytes already received
		offset += (size_t)count;
	}

	return 1;
}

// Calculate SHA-256 from the beginning of an open file
int file_sha256(FILE* file, unsigned char digest[SHA256_LEN]) {
	// Seek to the beginning before hashing the file contents
	if (fseek(file, 0, SEEK_SET) != 0) {
		perror("Unable to seek file for SHA-256");
		return 0;
	}

	// Allocate and initialize the SHA-256 calculation
	EVP_MD_CTX* context = EVP_MD_CTX_new();
	if (context == NULL) {
		fprintf(stderr, "Unable to allocate SHA-256 context.\n");
		return 0;
	}

	// Initialize the digest context to calculate SHA-256
	int success = EVP_DigestInit_ex(context, EVP_sha256(), NULL) == 1;

	// Hash each chunk while checking file and digest errors
	unsigned char buffer[16384];
	while (success) {
		size_t count = fread(buffer, 1, sizeof(buffer), file);
		if (ferror(file)) {
			perror("Unable to read file for SHA-256");
			EVP_MD_CTX_free(context);
			return 0;
		}

		// Stop reading when the end of the file is reached
		if (count == 0)
			break;

		// Add the current file chunk to the checksum calculation
		success = EVP_DigestUpdate(context, buffer, count) == 1;
	}

	unsigned int length = 0;

	// Finalize the checksum if hashing has succeeded
	if (success)
		success = EVP_DigestFinal_ex(context, digest, &length) == 1 && length == SHA256_LEN;

	// Release the digest context regardless of success or failure
	EVP_MD_CTX_free(context);

	// Report a failed checksum calculation
	if (!success)
		fprintf(stderr, "Unable to calculate SHA-256 checksum.\n");

	return success;
}

// Send a message type as a single byte
int send_message_type(int connection, enum MessageType type) {
	// Encode the message type without relying on the enum storage size
	uint8_t value = (uint8_t)type;
	return send_bytes(connection, &value, sizeof(value));
}

// Read and validate a single message type byte
int receive_message_type(int connection, enum MessageType* type) {
	// Read one message type byte and retry if a signal interrupts the read
	uint8_t value;
	ssize_t received;
	do {
		received = recv(connection, &value, sizeof(value), 0);
	} while (received < 0 && errno == EINTR);

	// Report a socket error or a missing message type
	if (received < 0) {
		perror("Unable to receive message type");
		return 0;
	}

	// Reject a connection that ends before the message type arrives
	if (received == 0) {
		fprintf(stderr, "Connection ended before the message type arrived.\n");
		return 0;
	}

	// Reject unknown message types before passing them to the caller
	if (value < OFFER || value > CHUNK) {
		fprintf(stderr, "Received an invalid message type.\n");
		return 0;
	}

	*type = (enum MessageType)value;
	return 1;
}

// Read one message line without consuming bytes from the next message
int receive_line(int connection, char* line, size_t capacity) {
	// Read up to a newline while leaving room for the string terminator
	size_t length = 0;
	while (capacity > 0) {
		unsigned char character;
		ssize_t received = recv(connection, &character, 1, 0);

		// Retry the read if a signal interrupts it
		if (received < 0 && errno == EINTR)
			continue;

		// Report a socket error and stop reading
		if (received < 0) {
			perror("Unable to receive message");
			return 0;
		}

		// Reject a connection that closes before the newline
		if (received == 0) {
			fprintf(stderr, "Connection ended before the message was complete.\n");
			return 0;
		}

		// Terminate the string when the complete line arrives
		if (character == '\n') {
			line[length] = '\0';
			return 1;
		}

		// Reject an embedded string terminator
		if (character == '\0') {
			fprintf(stderr, "Message contains an invalid character.\n");
			return 0;
		}

		// Stop before the next character would leave no room for the terminator
		if (length + 1 >= capacity)
			break;

		// Append the character to the message buffer
		line[length++] = (char)character;
	}

	// Reject a message that does not fit in the supplied buffer
	fprintf(stderr, "Message is too long.\n");
	return 0;
}

// Send a 32-bit unsigned integer in network byte order
int send_u32(int connection, uint32_t value) {
	uint32_t wire = htonl(value);
	return send_bytes(connection, &wire, sizeof(wire));
}

// Receive a 32-bit unsigned integer and convert it to host byte order
int receive_u32(int connection, uint32_t* value) {
	uint32_t wire;
	if (!receive_bytes(connection, &wire, sizeof(wire)))
		return 0;

	*value = ntohl(wire);
	return 1;
}

// Send ERROR followed by its reason byte
int send_error(int connection, enum ErrorReason reason) {
	uint8_t value = (uint8_t)reason;
	return send_message_type(connection, ERROR) && send_bytes(connection, &value, sizeof(value));
}

// Read the reason byte that follows ERROR
int receive_reason(int connection, uint8_t* reason) {
	return receive_bytes(connection, reason, sizeof(*reason));
}

// Describe an ERROR reason for the user
const char* error_reason_text(uint8_t reason) {
	switch (reason) {
		case REASON_HASH_MISMATCH:
			return "the saved file did not match the SHA-256 checksum";
		case REASON_DISK_FULL:
			return "the receiver does not have enough free disk space";
		case REASON_BAD_REQUEST:
			return "the receiver rejected a malformed message";
		case REASON_INTERNAL:
			return "the receiver could not create, write, or read the file";
		default:
			return "unknown reason";
	}
}

// Fill a buffer with random bytes from the kernel
int random_bytes(void* buffer, size_t length) {
	FILE* source = fopen("/dev/urandom", "rb");
	if (source == NULL) {
		perror("Unable to open /dev/urandom");
		return 0;
	}

	// Read every requested byte before closing the random source
	size_t count = fread(buffer, 1, length, source);
	fclose(source);
	if (count != length) {
		fprintf(stderr, "Unable to read random bytes.\n");
		return 0;
	}

	return 1;
}
