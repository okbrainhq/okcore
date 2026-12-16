# OkCore build, test and SDK tooling.
# Needs: GNU make (3.81+), POSIX sh, a C11 cc and ar. Offline; no downloads.
# See docs/build.md for details. `make help` lists the targets.

VERSION    = 0.1.0
B          = build
CFLAGS    ?= -O2
OK_CFLAGS  = -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude -Ibuild -Wall -Wextra -Wpedantic
DEPFLAGS   = -MMD -MP

# Map the source dir out of debug info so artifacts carry no absolute paths.
PREFIX_MAP := $(shell $(CC) -ffile-prefix-map=a=b -x c -E - </dev/null >/dev/null 2>&1 && echo '-ffile-prefix-map=$(CURDIR)=.')
ALL_CFLAGS  = $(OK_CFLAGS) $(PREFIX_MAP) $(CPPFLAGS) $(CFLAGS)
CC_VERSION := $(shell $(CC) --version 2>/dev/null | sed -n 1p)
# Anything that changes this string rebuilds every object and re-runs C suites.
BUILD_CONFIG = make=$(MAKE_VERSION) cc=$(CC) [$(CC_VERSION)] ar=$(AR) cflags=$(ALL_CFLAGS) ldflags=$(LDFLAGS) ldlibs=$(LDLIBS)

SRCS      := $(wildcard src/*.c)
OBJS      := $(SRCS:src/%.c=$(B)/obj/src/%.o)
EX_SRCS   := $(wildcard examples/hello/*.c)
EX_OBJS   := $(EX_SRCS:examples/hello/%.c=$(B)/obj/hello/%.o)
TEST_BINS := $(patsubst tests/%.c,$(B)/%,$(wildcard tests/test_*.c))
ASSETS     = /index.html=examples/hello/index.html /app.js=examples/hello/app.js \
             /app.css=examples/hello/app.css /ok/ok.css=web/ok.css /ok/ok.js=web/ok.js
ASSET_FILES = $(foreach a,$(ASSETS),$(word 2,$(subst =, ,$(a))))

sq = '$(subst ','\'',$(1))'
CHECK = MAKE='$(MAKE)' OK_BUILD_CONFIG=$(call sq,$(BUILD_CONFIG)) sh tools/check.sh

all: $(B)/libokcore.a $(B)/ok-embed $(B)/hello

# --- stamps: rewritten only when their content changes ---------------------
STAMP_config = $(BUILD_CONFIG)
STAMP_lib    = $(OBJS)
STAMP_hello  = $(EX_OBJS)
$(B)/%.stamp: FORCE
	@mkdir -p $(@D); printf '%s\n' $(call sq,$(STAMP_$*)) > $@.tmp; \
	if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

# --- library ---------------------------------------------------------------
$(B)/obj/src/%.o: src/%.c $(B)/config.stamp
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(DEPFLAGS) -c $< -o $@

$(B)/libokcore.a: $(OBJS) $(B)/lib.stamp
	@test -n "$(OBJS)" || { echo "error: no src/*.c" >&2; exit 1; }
	@rm -f $@
	$(AR) rcs $@ $(OBJS)

# --- embed tool and generated assets ---------------------------------------
$(B)/ok-embed: tools/embed.c $(B)/config.stamp
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(DEPFLAGS) -MT $@ -MF $@.d $(LDFLAGS) -o $@ tools/embed.c $(LDLIBS)

$(B)/assets.h: $(B)/ok-embed $(ASSET_FILES)
	$(B)/ok-embed $(ASSETS) > $@.tmp || { rm -f $@.tmp; exit 1; }
	@mv -f $@.tmp $@

# --- example and tests ------------------------------------------------------
$(B)/obj/hello/%.o: examples/hello/%.c $(B)/assets.h $(B)/config.stamp
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(DEPFLAGS) -c $< -o $@

$(B)/hello: $(EX_OBJS) $(B)/libokcore.a $(B)/hello.stamp
	$(CC) $(LDFLAGS) -o $@ $(EX_OBJS) $(B)/libokcore.a $(LDLIBS)

$(B)/test_%: tests/test_%.c $(B)/libokcore.a $(B)/config.stamp
	$(CC) $(ALL_CFLAGS) $(DEPFLAGS) -MT $@ -MF $@.d $(LDFLAGS) -o $@ $< $(B)/libokcore.a $(LDLIBS)

tests: $(TEST_BINS)

run: $(B)/hello
	$(B)/hello $(if $(PORT),--port $(PORT)) $(ARGS)

# --- checks (tools/check.sh): SUITES="unit web http sdk selftest" ----------
check-plan:
	@$(CHECK) plan $(SUITES)
check:
	@$(CHECK) check $(SUITES)
test test-full:
	@$(CHECK) test $(SUITES)

# --- SDK ---------------------------------------------------------------------
sdk: $(B)/libokcore.a $(B)/ok-embed $(B)/assets.h
	@sh tools/sdk.sh stage $(B)/sdk $(VERSION)

clean:
	rm -rf $(B)

help:
	@echo 'make            build/libokcore.a build/ok-embed build/hello'
	@echo 'make run        run build/hello  (PORT=N -> --port N, ARGS=...)'
	@echo 'make tests      build C unit test binaries (build/test_*)'
	@echo 'make check-plan read-only: which suites would run and why'
	@echo 'make check      run only suites whose inputs changed since last pass'
	@echo 'make test       run all suites unconditionally (alias: test-full)'
	@echo 'make sdk        stage build/sdk (version $(VERSION))'
	@echo 'make clean      remove build/'

-include $(wildcard $(B)/*.d $(B)/obj/*/*.d)

FORCE:
.PHONY: all tests run check-plan check test test-full sdk clean help FORCE
.SUFFIXES:
.DELETE_ON_ERROR:
