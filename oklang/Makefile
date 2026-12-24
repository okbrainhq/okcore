CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic

# Built beside the target and renamed, so a running ./ok is never half-written.
ok: src/ok.c
	$(CC) $(CFLAGS) -o $@.new src/ok.c
	mv -f $@.new $@

# The same compiler, but it emits faster C with the same results; see "Faster C" in GUIDE.md.
ok-opt: src/ok.c
	$(CC) $(CFLAGS) -DOKLANG_OPTIMIZE -o $@.new src/ok.c
	mv -f $@.new $@

# The whole suite runs for both compilers.
test: ok ok-opt
	CC="$(CC)" sh tests/run.sh
	CC="$(CC)" OK_MODE=-v1 sh tests/run.sh
	CC="$(CC)" OK=./ok-opt OK_TEST_DIR=build/test-opt sh tests/run.sh
	CC="$(CC)" OK=./ok-opt OK_TEST_DIR=build/test-opt OK_MODE=-v1 sh tests/run.sh
	@if python3 -c 'import sys; sys.exit(sys.version_info < (3, 8))' 2> /dev/null; then \
		echo python3 tests/records/run.py; CC="$(CC)" python3 tests/records/run.py && \
		echo python3 tests/v7/run.py && CC="$(CC)" python3 tests/v7/run.py && \
		echo python3 tests/v8/run.py && CC="$(CC)" python3 tests/v8/run.py && \
		echo python3 tests/v8/random_loops.py && CC="$(CC)" python3 tests/v8/random_loops.py --dir build/fuzz-v8 && \
		CC="$(CC)" python3 tests/v8/random_loops.py --dir build/fuzz-v8 --ok ./ok-opt && \
		echo python3 tests/v8/floats.py && CC="$(CC)" python3 tests/v8/floats.py && \
		echo python3 tests/v8/random_buffers.py && CC="$(CC)" python3 tests/v8/random_buffers.py --dir build/fuzz-buffers && \
		CC="$(CC)" python3 tests/v8/random_buffers.py --dir build/fuzz-buffers --ok ./ok-opt && \
		echo python3 tests/v8/buffers.py && CC="$(CC)" python3 tests/v8/buffers.py && \
		echo python3 tests/v8/hoist.py && CC="$(CC)" python3 tests/v8/hoist.py && \
		echo python3 tests/v8/random_states.py && CC="$(CC)" python3 tests/v8/random_states.py --dir build/fuzz-states && \
		CC="$(CC)" python3 tests/v8/random_states.py --dir build/fuzz-states --ok ./ok-opt && \
		echo python3 tests/v8/states.py && CC="$(CC)" python3 tests/v8/states.py && \
		echo python3 tests/v8/random_fields.py && CC="$(CC)" python3 tests/v8/random_fields.py --dir build/fuzz-fields && \
		CC="$(CC)" python3 tests/v8/random_fields.py --dir build/fuzz-fields --ok ./ok-opt && \
		echo python3 tests/v8/buffer_fields.py && CC="$(CC)" python3 tests/v8/buffer_fields.py && \
		echo python3 tests/v8/random_views.py && CC="$(CC)" python3 tests/v8/random_views.py --dir build/fuzz-views && \
		CC="$(CC)" python3 tests/v8/random_views.py --dir build/fuzz-views --ok ./ok-opt && \
		echo python3 tests/v8/views.py && CC="$(CC)" python3 tests/v8/views.py && \
		echo python3 tests/v8/random_externs.py && CC="$(CC)" python3 tests/v8/random_externs.py --dir build/fuzz-externs && \
		CC="$(CC)" python3 tests/v8/random_externs.py --dir build/fuzz-externs --ok ./ok-opt && \
		echo python3 tests/v8/externs.py && CC="$(CC)" python3 tests/v8/externs.py && \
		echo python3 tests/v8/gcc_bounds.py && CC="$(CC)" python3 tests/v8/gcc_bounds.py && \
		echo python3 tests/v8/toolchain.py && CC="$(CC)" python3 tests/v8/toolchain.py; \
	else echo "note: no python3; skipping tests/records/run.py, tests/v7/run.py and tests/v8"; fi

# The comparisons with older compilers. Their sources come from the stored one of v0.7, tests/v8/ok-v7.c, and
# never from src/ok.c. All need python3; those of v0.6 and v0.5 are made with patch. What is missing fails.

# Every byte that both compilers give for every v0.2-v0.7 program here, for random ones and for invalid ones is
# that of v0.7, but for programs that it refuses because they are newer (NEW in compare.py). The compilers also
# run with AddressSanitizer and UBSan.
test-v7: ok ok-opt
	CC="$(CC)" python3 tests/v8/compare.py --seed $(SEED)

# The C of every v0.6 program here, and of random ones, is that of the v0.6 compiler.
test-v6: build/ok-v6.c
	CC="$(CC)" python3 tests/records/run.py --old build/ok-v6.c

# The same for v0.5 programs and the v0.5 compiler.
test-v5: build/ok-v5.c
	CC="$(CC)" python3 tests/records/run.py --old build/ok-v5.c

build/ok-v6.c build/ok-v5.c: tests/v8/old.py tests/v8/ok-v7.c tests/v7/ok-v7-to-v6.patch tests/records/ok-v6-to-v5.patch
	mkdir -p build
	python3 tests/v8/old.py $@

# More random programs than `make test` runs; another SEED gives other programs. Needs python3.
SEED ?= 1
fuzz: ok ok-opt
	CC="$(CC)" python3 tests/fuzz.py --programs 300 --cases 100 --seed $(SEED)
	CC="$(CC)" python3 tests/fuzz.py --programs 300 --cases 100 --seed $(SEED) --ok ./ok-opt --dir build/fuzz-opt
	CC="$(CC)" python3 tests/v7/run.py --rounds 300 --seed $(SEED)
	CC="$(CC)" python3 tests/v8/random_loops.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-v8
	CC="$(CC)" python3 tests/v8/random_loops.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-v8 --ok ./ok-opt
	CC="$(CC)" python3 tests/v8/run.py --rounds 300 --seed $(SEED)
	CC="$(CC)" python3 tests/v8/floats.py --rounds 300 --seed $(SEED)
	CC="$(CC)" python3 tests/v8/random_buffers.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-buffers
	CC="$(CC)" python3 tests/v8/random_buffers.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-buffers --ok ./ok-opt
	CC="$(CC)" python3 tests/v8/buffers.py --rounds 300 --seed $(SEED)
	CC="$(CC)" python3 tests/v8/hoist.py --seed $(SEED)
	CC="$(CC)" python3 tests/v8/random_states.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-states
	CC="$(CC)" python3 tests/v8/random_states.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-states --ok ./ok-opt
	CC="$(CC)" python3 tests/v8/states.py --rounds 600 --seed $(SEED)
	CC="$(CC)" python3 tests/v8/random_fields.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-fields
	CC="$(CC)" python3 tests/v8/random_fields.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-fields --ok ./ok-opt
	CC="$(CC)" python3 tests/v8/buffer_fields.py --rounds 600 --seed $(SEED)
	CC="$(CC)" python3 tests/v8/random_views.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-views
	CC="$(CC)" python3 tests/v8/random_views.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-views --ok ./ok-opt
	CC="$(CC)" python3 tests/v8/views.py --rounds 600 --seed $(SEED)
	CC="$(CC)" python3 tests/v8/random_externs.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-externs
	CC="$(CC)" python3 tests/v8/random_externs.py --programs 300 --cases 100 --seed $(SEED) --dir build/fuzz-externs --ok ./ok-opt
	CC="$(CC)" python3 tests/v8/externs.py --rounds 600 --seed $(SEED)
	CC="$(CC)" python3 tests/v8/shapes.py

# Whether the C compiler has one of two known errors (tests/v8/toolchain.py). One is with floats; with STRICT=--strict it fails then.
# The other one drops tests of indexes (GCC 14 to 16); it fails if the C of ok is not protected from that.
toolchain:
	CC="$(CC)" python3 tests/v8/toolchain.py $(STRICT)

clean:
	rm -rf ok ok.new ok-opt ok-opt.new build

.PHONY: toolchain test test-v5 test-v6 test-v7 fuzz clean
