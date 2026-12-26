CC ?= cc
AR ?= ar
CFLAGS ?= -O3
WARN = -std=c11 -Wall -Wextra -Wpedantic

.PHONY: all check
all: zvell

codec.o: codec.c zvell.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -DZVELL_LAGS=3 -DZVELL_PARALLEL -c $< -o $@

libzvell.a: codec.o
	$(AR) rcs $@ $<

zvell: cli.c libzvell.a zvell.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -DZVELL_PARALLEL -fopenmp $< libzvell.a $(LDFLAGS) -lFLAC -lmd -lm -o $@

bench: bench.c libzvell.a zvell.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $< libzvell.a $(LDFLAGS) -lFLAC -lm -o $@

test-seek: test_seek.c libzvell.a zvell.h
	$(CC) -I. $(CPPFLAGS) $(CFLAGS) $(WARN) -UNDEBUG $< libzvell.a $(LDFLAGS) -lm -o $@

check: zvell test-seek bench
	./test-seek
	python3 test.py ./zvell ./bench
