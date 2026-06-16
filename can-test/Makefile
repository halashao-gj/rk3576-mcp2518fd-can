CC ?= gcc
CFLAGS ?= -Wall -Wextra -O2

all: can-test

can-test: can-test.c
	$(CC) $(CFLAGS) $< -o $@

clean:
	rm -f can-test

.PHONY: all clean
