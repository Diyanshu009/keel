CC      ?= cc
CFLAGS  ?= -O2 -g -std=c11 -Wall -Wextra -Wpedantic -Werror
CPPFLAGS = -Iinclude -Isrc
SRC      = src/storage.c src/btree.c src/crc32.c src/vfs_posix.c src/vfs_sim.c
SMALL    = -DKEEL_LCAP=4 -DKEEL_ICAP=4

.PHONY: all test test-asan valgrind bench mutations clean

all: build/test build/test_small build/bench

build:
	mkdir -p build

build/test: $(SRC) tests/test_keel.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $^

# Same tests with 4-entry nodes: a few hundred keys build a 5-6 level tree,
# so splits, root growth and buffer-pool eviction all get exercised.
build/test_small: $(SRC) tests/test_keel.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SMALL) -o $@ $^

build/bench: $(SRC) bench/bench.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $^

test: build/test build/test_small
	./build/test
	./build/test_small

test-asan: | build
	$(CC) $(CPPFLAGS) -O1 -g -std=c11 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer $(SMALL) -o build/test_asan $(SRC) tests/test_keel.c
	./build/test_asan 200

valgrind: build/test_small
	valgrind --leak-check=full --error-exitcode=1 ./build/test_small 40

bench: build/bench
	./build/bench

# Break the durability protocol three ways and check the crash tests notice each one.
mutations:
	python3 tests/mutations.py

clean:
	rm -rf build
