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

static void receive_contents(int, const char*);
static uint8_t verify_received_file(int, FILE*, bool*);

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
	uint32_t transfer_id;
	char offered_name[MAX_FILE_NAME_LEN];
	char size_line[32];

	// Read the message type that should begin a file offer
	if (!receive_message_type(connection, &message))
		return;

	// Reject a message that does not begin a file offer
	if (message != OFFER) {
		fprintf(stderr, "Expected an OFFER message.\n");
		send_error(connection, REASON_BAD_REQUEST);
		return;
	}

	// Read the transfer ID, the filename line, and the size line of the offer
	if (!receive_u32(connection, &transfer_id) ||
	    !receive_line(connection, offered_name, sizeof(offered_name)) ||
	    !receive_line(connection, size_line, sizeof(size_line))) {
		send_error(connection, REASON_BAD_REQUEST);
		return;
	}

	char* end;
	errno = 0;

	// Convert the declared size and reject invalid or overflowing values
	uintmax_t file_size = strtoumax(size_line, &end, 10);
	if (size_line[0] == '\0' || strspn(size_line, "0123456789") != strlen(size_line) ||
	    errno != 0 || *end != '\0') {
		fprintf(stderr, "The sender offered an invalid file size.\n");
		send_error(connection, REASON_BAD_REQUEST);
		return;
	}

	// Keep only the filename so the sender cannot select another directory
	const char* filename = strrchr(offered_name, '/');
	filename = filename == NULL ? offered_name : filename + 1;
	if (filename[0] == '\0' || strcmp(filename, ".") == 0 ||
	    strcmp(filename, "..") == 0) {
		fprintf(stderr, "The sender offered an invalid filename.\n");
		send_error(connection, REASON_BAD_REQUEST);
		return;
	}

	// Combine the chosen directory with the original filename
	char path[DEST_PATH_LEN];
	int length = snprintf(path, DEST_PATH_LEN, "%s/%s", directory, filename);
	if (length < 0 || length >= DEST_PATH_LEN) {
		fprintf(stderr, "The destination path is too long.\n");
		send_error(connection, REASON_INTERNAL);
		return;
	}

	// Ask the receiver whether to accept or decline this file
	printf("[%08" PRIx32 "] Incoming file: %s (%" PRIuMAX " bytes)\nSave to: %s\n",
	       transfer_id, filename, file_size, path);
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
		send_error(connection, REASON_INTERNAL);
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

	// Receive CHUNK messages until the offered byte count has arrived
	uint8_t reason = 0;				// Local failure to report, 0 when there is none
	bool peer_stopped = false;		// The connection failed, so nothing more can be sent
	unsigned char buffer[CHUNK_MAX_LEN];
	uintmax_t remaining = file_size;
	while (remaining > 0) {
		// Read the type of the next message, which must be a CHUNK
		if (!receive_message_type(connection, &message)) {
			peer_stopped = true;
			break;
		}
		if (message != CHUNK) {
			fprintf(stderr, "Expected a CHUNK message.\n");
			reason = REASON_BAD_REQUEST;
			break;
		}

		// Read the chunk length and reject lengths that could overflow the buffer or the file
		uint32_t chunk_length;
		if (!receive_u32(connection, &chunk_length)) {
			peer_stopped = true;
			break;
		}
		if (chunk_length == 0 || chunk_length > CHUNK_MAX_LEN || chunk_length > remaining) {
			fprintf(stderr, "The sender sent an invalid chunk length.\n");
			reason = REASON_BAD_REQUEST;
			break;
		}

		// Read the whole chunk even if it arrives in several TCP segments
		if (!receive_bytes(connection, buffer, chunk_length)) {
			peer_stopped = true;
			break;
		}

		// Write the received chunk to the destination file
		if (fwrite(buffer, 1, chunk_length, file) != chunk_length) {
			reason = errno == ENOSPC ? REASON_DISK_FULL : REASON_INTERNAL;
			perror("Unable to save received file");
			break;
		}

		// Subtract the bytes successfully saved from the remaining total
		remaining -= chunk_length;
	}

	// Verify the checksum only after all file bytes have been saved
	if (remaining == 0 && reason == 0 && !peer_stopped) {
		reason = verify_received_file(connection, file, &peer_stopped);
	}

	// Close the file and treat any buffered write failure as an error
	if (fclose(file) != 0) {
		int error = errno;
		perror("Unable to close destination file");
		if (reason == 0)
			reason = error == ENOSPC ? REASON_DISK_FULL : REASON_INTERNAL;
	}

	// Keep the completed file or remove an incomplete transfer
	bool success = remaining == 0 && reason == 0 && !peer_stopped;
	if (success) {
		printf("[%08" PRIx32 "] SHA-256 verified. File saved to %s\n", transfer_id, path);
	} else if (remove(path) != 0) {
		perror("Unable to remove incomplete file");
	}

	// Send the final result while the connection is still usable
	if (success)
		send_message_type(connection, SUCCESS);
	else if (!peer_stopped)
		send_error(connection, reason);
}

// Verify the saved file against the checksum supplied in FINISH, returning 0 or an ERROR reason
static uint8_t verify_received_file(int connection, FILE* file, bool* peer_stopped) {
	enum MessageType message;

	// Read the message type that follows the file contents
	if (!receive_message_type(connection, &message)) {
		*peer_stopped = true;
		return REASON_INTERNAL;
	}

	// Reject a message that does not mark the end of the transfer
	if (message != FINISH) {
		fprintf(stderr, "Expected a FINISH message after the file.\n");
		return REASON_BAD_REQUEST;
	}

	// Read the complete reference checksum from the sender
	unsigned char expected[SHA256_LEN];
	if (!receive_bytes(connection, expected, sizeof(expected))) {
		*peer_stopped = true;
		return REASON_INTERNAL;
	}

	// Flush saved bytes before reading the file back for verification
	if (fflush(file) != 0) {
		int error = errno;
		perror("Unable to flush received file");
		return error == ENOSPC ? REASON_DISK_FULL : REASON_INTERNAL;
	}

	// Calculate the checksum of the saved file
	unsigned char actual[SHA256_LEN];
	if (!file_sha256(file, actual)) {
		return REASON_INTERNAL;
	}

	// Reject a checksum mismatch before reporting success
	if (memcmp(expected, actual, SHA256_LEN) != 0) {
		fprintf(stderr, "SHA-256 checksum mismatch.\n");
		return REASON_HASH_MISMATCH;
	}

	// Confirm that the saved file matches the reference checksum
	return 0;
}
