CC      := gcc
CFLAGS  := -std=c99 -O2 -Wall -Wextra -Wpedantic -Wshadow -Isrc \
           -D_POSIX_C_SOURCE=200809L
LDFLAGS :=
TARGET  := tinyinit

PREFIX  ?= /usr/local
BINDIR  := $(DESTDIR)$(PREFIX)/bin

SAN_FLAGS := -std=c99 -g3 -Wall -Wextra -Wpedantic -Wshadow -Isrc \
             -D_POSIX_C_SOURCE=200809L \
             -fsanitize=address,undefined

SRCS := src/tinyinit.c
OBJS := $(SRCS:.c=.o)

.PHONY: all debug run install uninstall clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

debug: CFLAGS += -g3 -fsanitize=address,undefined
debug: LDFLAGS += -fsanitize=address,undefined
debug: clean all

run: $(TARGET)
	./$(TARGET)

install: $(TARGET)
	install -d $(BINDIR)
	install -m 755 $(TARGET) $(BINDIR)/$(TARGET)

uninstall:
	rm -f $(BINDIR)/$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET)
