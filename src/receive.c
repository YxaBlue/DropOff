#include "receive.h"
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

#define DEST_PATH_LEN 4096
#define RECEIVE_BUFFER_LEN 16384

static void receive_contents(int, const char*);
static enum MessageType verify_received_file(int, FILE*);

void receive_file(void) {
	// Ask the user which existing directory should receive the file
	char directory[DEST_PATH_LEN];
	if (!read_path("Directory to save received files: ", directory, DEST_PATH_LEN)) return;

	// Check that the selected path is an existing directory
	struct stat information;
	if (stat(directory, &information) < 0) {
		perror("Unable to inspect destination directory");
		return;
	}
	if (!S_ISDIR(information.st_mode)) {
		fprintf(stderr, "The destination path must be a directory.\n");
		return;
	}

	// Open a TCP socket to listen for incoming transfers
	int listener = socket(AF_INET, SOCK_STREAM, 0);
	if (listener < 0) {
		perror("Unable to create socket");
		return;
	}

	// Allow the listening port to be reused after an earlier connection closes
	int reuse = 1;
	if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
		perror("Unable to reuse port");
		close(listener);
		return;
	}

	// Listen on every local IPv4 interface including localhost
	struct sockaddr_in address = {
		.sin_family = AF_INET,
		.sin_port = htons(DROPOFF_PORT),
		.sin_addr.s_addr = htonl(INADDR_ANY)
	};
	if (bind(listener, (struct sockaddr*)&address, sizeof(address)) < 0 ||
	    listen(listener, 1) < 0) {
		perror("Unable to listen to port");
		close(listener);
		return;
	}

	// Display the listening port before waiting for a connection
	printf("Listening on all IPv4 interfaces on port %d. Waiting for a sender.\n", DROPOFF_PORT);
	fflush(stdout);

	// Accept one sender and handle its offer and file transfer
	int connection = accept(listener, NULL, NULL);
	while (connection < 0 && errno == EINTR) {
		connection = accept(listener, NULL, NULL);
	}

	// Report a failed connection attempt
	if (connection < 0) {
		perror("Unable to accept sender connection");
	}

	// Receive the offered file when a sender connects
	if (connection >= 0) {
		receive_contents(connection, directory);
		close(connection);
	}

	// Release the listening socket after the transfer attempt
	close(listener);
}

// Handle the file offer and save accepted contents to the selected directory
static void receive_contents(int connection, const char* directory) {
	enum MessageType message;
	char offered_name[MAX_FILE_NAME_LEN];

	// Read the offer message and the filename supplied by the sender
	if (!receive_message_type(connection, &message)) {
		send_message_type(connection, ERROR);
		return;
	}

	// Reject a message that does not begin a file offer
	if (message != OFFER) {
		fprintf(stderr, "Expected an OFFER message.\n");
		send_message_type(connection, ERROR);
		return;
	}

	// Read the filename payload after the offer type
	if (!receive_line(connection, offered_name, MAX_FILE_NAME_LEN))
		return;

	// Read and validate the declared byte count before accepting the file
	char size_line[32];
	if (!receive_line(connection, size_line, sizeof(size_line))) {
		send_message_type(connection, ERROR);
		return;
	}

	char* end;
	errno = 0;

	// Convert the declared size and reject invalid or overflowing values
	uintmax_t file_size = strtoumax(size_line, &end, 10);
	if (size_line[0] == '\0' || strspn(size_line, "0123456789") != strlen(size_line) ||
	    errno != 0 || *end != '\0') {
		fprintf(stderr, "The sender offered an invalid file size.\n");
		send_message_type(connection, ERROR);
		return;
	}

	// Keep only the filename so the sender cannot select another directory
	const char* filename = strrchr(offered_name, '/');
	filename = filename == NULL ? offered_name : filename + 1;
	if (filename[0] == '\0' || strcmp(filename, ".") == 0 ||
	    strcmp(filename, "..") == 0) {
		fprintf(stderr, "The sender offered an invalid filename.\n");
		send_message_type(connection, ERROR);
		return;
	}

	// Combine the chosen directory with the original filename
	char path[DEST_PATH_LEN];
	int length = snprintf(path, DEST_PATH_LEN, "%s/%s", directory, filename);
	if (length < 0 || length >= DEST_PATH_LEN) {
		fprintf(stderr, "The destination path is too long.\n");
		send_message_type(connection, ERROR);
		return;
	}

	// Ask the receiver whether to accept or decline this file
	printf("Incoming file: %s\nSave to: %s\n", filename, path);
	char decision[MAX_MSG_LEN];
	while (true) {
		// Decline the offer if the user input ends or cannot be read
		if (!read_path("Accept this file? (y/n): ", decision, MAX_MSG_LEN)) {
			send_message_type(connection, DECLINE);
			return;
		}

		// Tell the sender when the user declines the offer
		if (strcmp(decision, "n") == 0 || strcmp(decision, "N") == 0) {
			send_message_type(connection, DECLINE);
			printf("File declined.\n");
			return;
		}

		// Continue with the transfer when the user accepts the offer
		if (strcmp(decision, "y") == 0 || strcmp(decision, "Y") == 0)
			break;

		fprintf(stderr, "Enter y to accept or n to decline.\n");
	}

	// Create a new destination file without replacing an existing file
	FILE* file = fopen(path, "w+bx");
	if (file == NULL) {
		perror("Unable to create destination file");
		send_message_type(connection, ERROR);
		return;
	}

	// Allow the sender to start transferring the file contents
	if (!send_message_type(connection, ACCEPT)) {
		// Close the destination file after the response fails
		if (fclose(file) != 0)
			perror("Unable to close destination file");

		// Remove the empty file left by the failed acceptance
		if (remove(path) != 0)
			perror("Unable to remove incomplete file");

		return;
	}

	// Receive exactly the offered byte count before reading FINISH
	enum MessageType result = ERROR;
	unsigned char buffer[RECEIVE_BUFFER_LEN];
	uintmax_t remaining = file_size;
	while (remaining > 0) {
		// Limit the read to the file bytes that are still expected
		size_t wanted = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
		ssize_t count = recv(connection, buffer, wanted, 0);

		// Retry the read if a signal interrupts it
		if (count < 0 && errno == EINTR) continue;

		// Stop the transfer if receiving fails
		if (count < 0) {
			perror("Unable to receive file");
			break;
		}

		// Reject a stream that ends before the declared file size
		if (count == 0) {
			fprintf(stderr, "Connection ended before the complete file arrived.\n");
			break;
		}

		// Write the received chunk to the destination file
		if (fwrite(buffer, 1, (size_t)count, file) != (size_t)count) {
			perror("Unable to save received file");
			break;
		}

		// Subtract the bytes successfully saved from the remaining total
		remaining -= (size_t)count;
	}

	// Verify the checksum only after all file bytes have been saved
	if (remaining == 0) {
		result = verify_received_file(connection, file);
	}

	// Close the file and treat any buffered write failure as an error
	if (fclose(file) != 0) {
		perror("Unable to close destination file");
		result = ERROR;
	}

	// Keep the completed file or remove an incomplete transfer
	if (result == SUCCESS) {
		printf("SHA-256 verified. File saved to %s\n", path);
	} else if (remove(path) != 0) {
		perror("Unable to remove incomplete file");
	}

	// Send the final success or error flag to the sender
	send_message_type(connection, result);
}

// Verify the saved file against the checksum supplied in FINISH
static enum MessageType verify_received_file(int connection, FILE* file) {
	enum MessageType message;

	// Read the message type that follows the file contents
	if (!receive_message_type(connection, &message)) {
		return ERROR;
	}

	// Reject a message that does not mark the end of the transfer
	if (message != FINISH) {
		fprintf(stderr, "Expected a FINISH message after the file.\n");
		return ERROR;
	}

	// Read the complete reference checksum from the sender
	unsigned char expected[SHA256_LEN];
	if (!receive_bytes(connection, expected, sizeof(expected))) {
		return ERROR;
	}

	// Flush saved bytes before reading the file back for verification
	if (fflush(file) != 0) {
		perror("Unable to flush received file");
		return ERROR;
	}

	// Calculate the checksum of the saved file
	unsigned char actual[SHA256_LEN];
	if (!file_sha256(file, actual)) {
		return ERROR;
	}

	// Reject a checksum mismatch before reporting success
	if (memcmp(expected, actual, SHA256_LEN) != 0) {
		fprintf(stderr, "SHA-256 checksum mismatch.\n");
		return ERROR;
	}

	// Confirm that the saved file matches the reference checksum
	return SUCCESS;
}
