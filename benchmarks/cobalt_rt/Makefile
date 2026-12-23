# Build the Cobalt periodic task + multi-axis S-curve benchmark.
# On the target board, xeno-config reports the Xenomai 3 Cobalt flags.
XENO_CONFIG ?= xeno-config
CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra
XENO_CFLAGS := $(shell $(XENO_CONFIG) --posix --cflags 2>/dev/null)
XENO_LDFLAGS := $(shell $(XENO_CONFIG) --posix --ldflags 2>/dev/null)

all: cobalt_rt_bench

cobalt_rt_bench: cobalt_rt_bench.c
	$(CC) $(CFLAGS) $(XENO_CFLAGS) $< -o $@ $(XENO_LDFLAGS) -lm -lpthread

clean:
	rm -f cobalt_rt_bench

.PHONY: all clean
