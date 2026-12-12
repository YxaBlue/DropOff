#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <ctype.h>
#include <errno.h>
#include <string.h>
#include "send.h"
#include "receive.h"

void print_menu(void);
int accept_input(void);

int main(void) {
	bool running = true;

	while (running) {
		print_menu();
		int selection = accept_input();

		switch (selection) {
			case 1:
				send_file();
				break;
			case 2:
				receive_file();
				break;
			case 3:
				break;
			case 4:
				break;
			case 0:
			case -1:
				running = false;
				break;
		}
	}

	return ferror(stdin) ? EXIT_FAILURE : EXIT_SUCCESS;
}

// Prints main menu text to the user
void print_menu() {
	printf("DropOff v0.1.0\n\n");
	printf("What would you like to do?\n\n");
	printf("  (1) Send a file\n");
	printf("  (2) Receive a file\n");
	printf("  (3) Discover devices\n");
	printf("  (4) Pair a device\n");
	printf("  (0) Exit\n\n");
}

// Returns 0 through 4, or -1 when input ends or cannot be read
int accept_input(void) {
	char input[64];

	while (true) {
		printf("> ");
		fflush(stdout);

		// Prompt input from user
		if (fgets(input, sizeof(input), stdin) == NULL) {
			// Report a read error when input did not end normally
			if (ferror(stdin)) {
				perror("Unable to read input");
			}

			return -1;
		}

		// Discard an oversized line so it cannot become another selection
		if (strchr(input, '\n') == NULL && !feof(stdin)) {
			int ch;
			while ((ch = getchar()) != '\n' && ch != EOF);

			// Stop if discarding the oversized input fails
			if (ferror(stdin)) {
				perror("Unable to read input");
				return -1;
			}

			printf("Invalid input. Enter a number from 0 to 3.\n");
			continue;
		}

		// Prepare the end pointer and clear the previous conversion error
		char* end;
		errno = 0;

		// Convert the input to a decimal menu selection
		long selection = strtol(input, &end, 10);
		if (end != input && errno == 0) {
			// Skip any whitespace after the number
			while (isspace((unsigned char)*end))
				end++;

			// Accept a valid selection with no trailing characters
			if (*end == '\0' && selection >= 0 && selection <= 3)
				return (int)selection;
		}

		printf("Invalid input. Enter a number from 0 to 3.\n");
	}
}
