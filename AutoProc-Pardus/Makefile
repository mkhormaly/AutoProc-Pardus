
CC = gcc

CFLAGS = -Wall -Wextra -O2 -std=c11
CPPFLAGS = -D_GNU_SOURCE -Iinclude

TARGET = build/autoproc

SOURCES = \
    src/observer.c \
    src/controller.c \
    src/daemon.c \
    src/log.c

all: $(TARGET)

$(TARGET): $(SOURCES)
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SOURCES) -o $(TARGET)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -rf build

.PHONY: all run clean
