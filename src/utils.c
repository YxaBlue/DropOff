#include "utils.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <sys/socket.h>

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

int send_message_type(int connection, enum MessageType type) {
	// Encode the message type without relying on the enum storage size
	uint8_t value = (uint8_t)type;
	return send_bytes(connection, &value, sizeof(value));
}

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
	if (received == 0) {
		fprintf(stderr, "Connection ended before the message type arrived.\n");
		return 0;
	}

	// Reject unknown message types before passing them to the caller
	if (value < OFFER || value > CANCEL) {
		fprintf(stderr, "Received an invalid message type.\n");
		return 0;
	}

	*type = (enum MessageType)value;
	return 1;
}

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
