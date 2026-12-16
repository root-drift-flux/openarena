CC ?= gcc
AR ?= ar
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -g
CPPFLAGS ?=
LDFLAGS ?=
LDLIBS ?=
CLANG_FORMAT ?= clang-format
CLANG_TIDY ?= clang-tidy
WERROR ?= 0

ifeq ($(WERROR),1)
WERROR_FLAGS = -Werror
else
WERROR_FLAGS =
endif

PICFLAGS := $(shell $(CC) -fPIC -E -x c /dev/null >/dev/null 2>&1 && echo -fPIC)

FORMAT_SOURCES = openarena.c openarena.h tests/test_openarena.c \
	tests/stress_openarena.c fuzz/fuzz_openarena.c bench/bench_openarena.c \
	tests/package/main.c tests/package/main.cpp \
	tests/package/pic_probe.c

LIB_TARGET = libopenarena.a
LIB_OBJS = openarena.o
TEST_TARGET = test_openarena
TEST_OBJS = tests/test_openarena.o
STRESS_TARGET = stress_openarena
STRESS_OBJS = tests/stress_openarena.o
BENCH_TARGET = bench_openarena
BENCH_CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -O2 -g
BENCH_RUNS ?= 5
STRESS_ARGS ?=
FUZZ_CC ?= clang
FUZZ_CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -g -O1 \
	-fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer
FUZZ_TARGET = fuzz_openarena
FUZZ_TIME ?= 10
FUZZ_BUILD_CORPUS ?= .fuzz-corpus

all: $(LIB_TARGET)

$(LIB_TARGET): $(LIB_OBJS)
	$(AR) rcs $@ $^

%.o: %.c openarena.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WERROR_FLAGS) -I. -c -o $@ $<

openarena.o: CFLAGS += $(PICFLAGS)

$(TEST_TARGET): $(TEST_OBJS) $(LIB_TARGET)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TEST_OBJS) $(LIB_TARGET) $(LDLIBS)

$(STRESS_TARGET): $(STRESS_OBJS) $(LIB_TARGET)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(STRESS_OBJS) $(LIB_TARGET) $(LDLIBS)

$(BENCH_TARGET): bench/bench_openarena.c openarena.c openarena.h
	$(CC) $(CPPFLAGS) $(BENCH_CFLAGS) $(WERROR_FLAGS) -I. \
		-o $@ bench/bench_openarena.c openarena.c

test: $(TEST_TARGET)
	./$(TEST_TARGET)

stress: $(STRESS_TARGET)
	./$(STRESS_TARGET) $(STRESS_ARGS)

bench: $(BENCH_TARGET)
	./$(BENCH_TARGET) $(BENCH_RUNS)

fuzz:
	rm -rf $(FUZZ_BUILD_CORPUS)
	mkdir -p $(FUZZ_BUILD_CORPUS)
	cp fuzz/corpus/* $(FUZZ_BUILD_CORPUS)/
	$(FUZZ_CC) $(CPPFLAGS) $(FUZZ_CFLAGS) $(WERROR_FLAGS) -I. \
		-o $(FUZZ_TARGET) fuzz/fuzz_openarena.c openarena.c
	./$(FUZZ_TARGET) $(FUZZ_BUILD_CORPUS) -max_total_time=$(FUZZ_TIME)

memcheck: $(TEST_TARGET) $(STRESS_TARGET)
	valgrind --leak-check=full --error-exitcode=1 ./$(TEST_TARGET)
	valgrind --leak-check=full --error-exitcode=1 ./$(STRESS_TARGET) 0x12345678 20000

sanitize:
	$(MAKE) clean
	$(MAKE) CFLAGS="-std=c11 -Wall -Wextra -Wpedantic -g -fsanitize=address,undefined -fno-omit-frame-pointer" \
		LDFLAGS="-fsanitize=address,undefined" test stress
	$(MAKE) clean

format:
	$(CLANG_FORMAT) -i $(FORMAT_SOURCES)

format-check:
	$(CLANG_FORMAT) --dry-run --Werror $(FORMAT_SOURCES)

tidy:
	$(CLANG_TIDY) -quiet openarena.c -- $(CPPFLAGS) $(CFLAGS) -I.
	$(CLANG_TIDY) -quiet tests/test_openarena.c -- $(CPPFLAGS) $(CFLAGS) -I.
	$(CLANG_TIDY) -quiet tests/stress_openarena.c -- $(CPPFLAGS) $(CFLAGS) -I.
	$(CLANG_TIDY) -quiet fuzz/fuzz_openarena.c -- $(CPPFLAGS) $(CFLAGS) -I.
	$(CLANG_TIDY) -quiet bench/bench_openarena.c -- $(CPPFLAGS) $(CFLAGS) -I.
	$(CLANG_TIDY) -quiet tests/package/main.c -- $(CPPFLAGS) $(CFLAGS) -I.
	$(CLANG_TIDY) -quiet tests/package/pic_probe.c -- $(CPPFLAGS) $(CFLAGS) -I.
	$(CLANG_TIDY) -quiet tests/package/main.cpp -- -std=c++11 -I.

werror:
	$(MAKE) clean
	$(MAKE) WERROR=1 test
	$(MAKE) WERROR=1 $(STRESS_TARGET) $(BENCH_TARGET)

clean:
	rm -f $(LIB_TARGET) $(LIB_OBJS) $(TEST_TARGET) $(TEST_OBJS) \
		$(STRESS_TARGET) $(STRESS_OBJS) $(BENCH_TARGET) $(FUZZ_TARGET)
	rm -f bench/*.o fuzz/*.o tests/*.o
	rm -rf $(FUZZ_BUILD_CORPUS)
	rm -f crash-* leak-* timeout-* oom-*

.PHONY: all test stress bench fuzz memcheck sanitize format format-check \
	tidy werror clean
