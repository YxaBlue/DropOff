#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <ctype.h>
#include <errno.h>
#include <string.h>

void print_menu(void);
int accept_input(void);

int main(void) {
	bool running = true;

	while (running) {
		print_menu();
		int selection = accept_input();

		switch (selection) {
			case 1:
				break;
			case 2:
				break;
			case 3:
				break;
			case 0:
			case -1:
				running = false;
				break;
		}
	}
	return ferror(stdin) ? EXIT_FAILURE : EXIT_SUCCESS;
}

void print_menu() {
	printf("DropOff v0.1.0\n\n");
	printf("What would you like to do?\n\n");
	printf("  (1) Send a file\n");
	printf("  (2) Receive a file\n");
	printf("  (3) Pair a device\n");
	printf("  (0) Exit\n\n");
}

// Returns 0 through 3, or -1 when input ends or cannot be read.
int accept_input(void) {
	char input[64];

	for (;;) {
		printf("> ");
		fflush(stdout);
		if (fgets(input, sizeof input, stdin) == NULL) {
			if (ferror(stdin)) {
				fprintf(stderr, "Error: could not read input.\n");
			}
			return -1;
		}

		// Discard an oversized line so it cannot become another selection.
		if (strchr(input, '\n') == NULL && !feof(stdin)) {
			int ch;
			while ((ch = getchar()) != '\n' && ch != EOF) {
			}
			if (ferror(stdin)) {
				fprintf(stderr, "Error: could not read input.\n");
				return -1;
			}
			printf("Invalid input. Enter a number from 0 to 3.\n");
			continue;
		}

		char *end;
		errno = 0;
		long selection = strtol(input, &end, 10);
		if (end != input && errno == 0) {
			while (isspace((unsigned char)*end)) {
				end++;
			}
			if (*end == '\0' && selection >= 0 && selection <= 3) {
				return (int)selection;
			}
		}
		printf("Invalid input. Enter a number from 0 to 3.\n");
	}
}
