CC := $(CROSS_COMPILE)gcc
CFLAGS := -std=gnu11 -O2 -Wall -Wextra -Werror
sbtest: sbtest.c
	$(CC) $(CFLAGS) -static -pthread -o $@ $<
clean:
	rm -f sbtest
.PHONY: clean
