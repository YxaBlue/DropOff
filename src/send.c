#include "send.h"
#include "utils.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define SOURCE_PATH_LEN 4096
#define SEND_BUFFER_LEN 16384

static void send_contents(FILE*, int, const char*, uintmax_t);

void send_file(void) {
	// Ask the user which file to send
	char path[SOURCE_PATH_LEN];
	if (!read_path("File to send: ", path, SOURCE_PATH_LEN)) return;

	// Extract the filename and check that it fits in an offer
	const char* filename = strrchr(path, '/');
	filename = filename == NULL ? path : filename + 1;
	if (filename[0] == '\0' || strlen(filename) >= MAX_FILE_NAME_LEN ||
	    strchr(filename, '\n') != NULL) {
		fprintf(stderr, "The filename is empty, too long, or contains a newline.\n");
		return;
	}

	// Check that the selected path refers to a regular file
	struct stat information;
	if (stat(path, &information) < 0) {
		perror("Unable to inspect source file");
		return;
	}
	if (!S_ISREG(information.st_mode)) {
		fprintf(stderr, "The source path must be a regular file.\n");
		return;
	}

	// Open the source file before connecting to the receiver
	FILE* file = fopen(path, "rb");
	if (file == NULL) {
		perror("Unable to open source file");
		return;
	}

	// Create the TCP socket used to send the offer and file
	int connection = socket(AF_INET, SOCK_STREAM, 0);
	if (connection < 0) {
		perror("Unable to create socket");
		fclose(file);
		return;
	}

	// Connect to the receiver at the selected address
	struct sockaddr_in address = {
		.sin_family = AF_INET,
		.sin_port = htons(DROPOFF_PORT),
		// TEMP: Use localhost until pairing resolves the receiver address
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK)
	};
	if (connect(connection, (struct sockaddr*)&address, sizeof(address)) < 0) {
		perror("Unable to connect to receiver");
		close(connection);
		fclose(file);
		return;
	}

	// Send the file offer and contents to the receiver
	send_contents(file, connection, filename, (uintmax_t)information.st_size);

	// Release the source file and connection after the attempt
	close(connection);
	fclose(file);
}

// Handle the file offer and transfer the accepted file contents
static void send_contents(FILE* file, int connection, const char* filename, uintmax_t file_size) {
	// Calculate the reference checksum before transferring the source file
	unsigned char digest[SHA256_LEN];
	if (!file_sha256(file, digest)) return;
	if (fseek(file, 0, SEEK_SET) != 0) {
		perror("Unable to rewind source file");
		return;
	}

	// Offer the original filename and byte count before sending contents
	char size_line[32];
	int size_length = snprintf(size_line, sizeof(size_line), "%" PRIuMAX "\n", file_size);
	if (!send_message_type(connection, OFFER) ||
	    !send_bytes(connection, filename, strlen(filename)) ||
	    !send_bytes(connection, "\n", 1) ||
	    !send_bytes(connection, size_line, (size_t)size_length))
		return;

	// Wait for the receiver to accept or decline the offered file
	enum MessageType decision;
	if (!receive_message_type(connection, &decision))
		return;

	// Stop the transfer when the receiver declines the offer
	if (decision == DECLINE) {
		printf("Receiver declined the file.\n");
		return;
	}

	// Report a destination error from the receiver
	if (decision == ERROR) {
		fprintf(stderr, "Receiver could not prepare the destination file.\n");
		return;
	}

	// Reject an unexpected response to the offer
	if (decision != ACCEPT) {
		fprintf(stderr, "Receiver returned an invalid offer response.\n");
		return;
	}

	// Read the source file and send its contents in chunks
	unsigned char buffer[SEND_BUFFER_LEN];
	uintmax_t remaining = file_size;
	while (remaining > 0) {
		size_t wanted = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
		size_t count = fread(buffer, 1, wanted, file);
		if (ferror(file)) {
			perror("Unable to read source file");
			return;
		}

		// Reject a source file that ends before its declared size
		if (count == 0) {
			fprintf(stderr, "Source file ended before its declared size.\n");
			return;
		}

		// Send every byte in the current file chunk
		if (!send_bytes(connection, buffer, count))
			return;

		// Subtract the bytes successfully sent from the remaining total
		remaining -= count;
	}

	// Finish the transfer with the reference SHA-256 checksum
	if (!send_message_type(connection, FINISH) ||
	    !send_bytes(connection, digest, sizeof(digest)))
		return;

	// Tell the receiver that no more transfer bytes will follow
	if (shutdown(connection, SHUT_WR) < 0) {
		perror("Unable to finish sending file");
		return;
	}

	// Read the final success or error flag from the receiver
	enum MessageType response;
	if (!receive_message_type(connection, &response)) {
		return;
	}

	// Confirm that the receiver saved and verified the file
	if (response == SUCCESS) {
		printf("File sent and verified by receiver using SHA-256.\n");
	}
	// Report that the receiver could not save or verify the file
	else if (response == ERROR) {
		fprintf(stderr, "Receiver reported ERROR: unable to save or verify the file.\n");
	}
	// Reject a missing or unexpected transfer result
	else {
		fprintf(stderr, "Receiver did not return a valid SUCCESS or ERROR response.\n");
	}
}
