CC      ?= cc
CFLAGS  ?= -O2 -std=c11 -D_GNU_SOURCE -Wall -Wextra -pthread
BINS     = bench_mutex bench_sem

all: $(BINS)

bench_mutex: bench_mutex.c mutex.h spinlock.h kernel_wait.h
	$(CC) $(CFLAGS) -o $@ bench_mutex.c

bench_sem: bench_sem.c sem.h mutex.h kernel_wait.h
	$(CC) $(CFLAGS) -o $@ bench_sem.c

run: all
	./bench_mutex
	./bench_sem

clean:
	rm -f $(BINS)

.PHONY: all run clean
