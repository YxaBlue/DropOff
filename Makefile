CC = gcc
CPPFLAGS = -Iinclude -D_DEFAULT_SOURCE
CFLAGS = -std=c11 -Wall -Wextra -O2 -pthread
LDLIBS = -lssl -lcrypto -pthread

TARGET = build/dropoff
FAKE_SENDER = build/fake_sender
SOURCES = $(wildcard src/*.c)
HEADERS = $(wildcard include/*.h)

.PHONY: all debug asan test clean

all: $(TARGET)

$(TARGET): $(SOURCES) $(HEADERS) Makefile
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(SOURCES) -o $@ $(LDLIBS)

debug:
	$(MAKE) clean
	$(MAKE) all CFLAGS="-std=c11 -Wall -Wextra -g -O0 -pthread"

asan:
	$(MAKE) clean
	$(MAKE) all CFLAGS="-std=c11 -Wall -Wextra -g -O1 -pthread -fsanitize=address -fno-omit-frame-pointer" LDFLAGS="$(LDFLAGS) -fsanitize=address"

# A sender that breaks the protocol on purpose, used by tests/failure_tests.sh
$(FAKE_SENDER): tests/fake_sender.c Makefile
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) tests/fake_sender.c -o $@ -lcrypto

test: all $(FAKE_SENDER)
	./tests/run_tests.sh
	./tests/failure_tests.sh

clean:
	rm -rf build
