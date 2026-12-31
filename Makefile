CC      := gcc
CFLAGS  := -std=c99 -O2 -Wall -Wextra -Wpedantic -Wshadow -Isrc \
           -D_POSIX_C_SOURCE=200809L
LDFLAGS :=
TARGET  := tinyinit

PREFIX  ?= /usr/local
BINDIR  := $(DESTDIR)$(PREFIX)/bin
MANDIR  := $(DESTDIR)$(PREFIX)/share/man/man1

SAN_FLAGS := -std=c99 -g3 -Wall -Wextra -Wpedantic -Wshadow -Isrc \
             -D_POSIX_C_SOURCE=200809L \
             -fsanitize=address,undefined

SRCS := src/tinyinit.c
OBJS := $(SRCS:.c=.o)

.PHONY: all debug run install uninstall clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)
	strip $(TARGET)

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

debug: CFLAGS += -g3 -fsanitize=address,undefined
debug: LDFLAGS += -fsanitize=address,undefined
debug: clean all

run: $(TARGET)
	./$(TARGET) -c tinyinit.conf

install: $(TARGET) tinyinit.1
	install -d $(BINDIR) $(MANDIR)
	install -m 755 $(TARGET) $(BINDIR)/$(TARGET)
	install -m 644 tinyinit.1 $(MANDIR)/tinyinit.1

uninstall:
	rm -f $(BINDIR)/$(TARGET) $(MANDIR)/tinyinit.1

clean:
	rm -f $(OBJS) $(TARGET)
