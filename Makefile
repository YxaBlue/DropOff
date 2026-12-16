CC = gcc
CPPFLAGS = -Iinclude -D_DEFAULT_SOURCE
CFLAGS = -std=c11 -Wall -Wextra -O2 -pthread
LDLIBS = -lssl -lcrypto -pthread

TARGET = build/dropoff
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

test: all
	./tests/run_tests.sh

clean:
	rm -rf build
