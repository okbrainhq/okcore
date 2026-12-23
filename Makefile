# OkCore build, test and SDK tooling.
# Needs: GNU make (3.81+), POSIX sh, a C11 cc and ar. Offline; no downloads.
# See docs/build.md for details. `make help` lists the targets.

# SDK version comes from the public header (tools/sdk.sh rejects a mismatching VERSION=).
VERSION   := $(shell sed -n 's/^\#define OK_VERSION "\([^"]*\)".*/\1/p' include/ok/ok.h 2>/dev/null)
B          = build
CFLAGS    ?= -O2
OK_CFLAGS  = -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Iinclude -Ibuild -Wall -Wextra -Wpedantic
OKLANG_CFLAGS = -std=c11 -Wall -Wextra -Wpedantic $(PREFIX_MAP) $(CPPFLAGS) $(CFLAGS)
DEPFLAGS   = -MMD -MP

# Map the source dir out of debug info so artifacts carry no absolute paths.
PREFIX_MAP := $(shell $(CC) -ffile-prefix-map=a=b -x c -E - </dev/null >/dev/null 2>&1 && echo '-ffile-prefix-map=$(CURDIR)=.')
ALL_CFLAGS  = $(OK_CFLAGS) $(PREFIX_MAP) $(CPPFLAGS) $(CFLAGS)
CC_VERSION := $(shell $(CC) --version 2>/dev/null | sed -n 1p)
CC_PATH    := $(shell command -v $(firstword $(CC)) 2>/dev/null)
# Anything that changes this string rebuilds every object and re-runs C suites.
BUILD_CONFIG = make=$(MAKE_VERSION) cc=$(CC) [$(CC_PATH) $(CC_VERSION)] ar=$(AR) cflags=$(ALL_CFLAGS) ldflags=$(LDFLAGS) ldlibs=$(LDLIBS)

# -i/-n/-t would let check/test pass on stale or unbuilt binaries.
# GNU make 4+ keeps single-letter flags in the first word (overrides after "--");
# GNU make 3.81 places "-flags" after "--long" flags. tools/check.sh also probes.
EMPTY :=
SPACE := $(EMPTY) $(EMPTY)
MF_PRE = $(filter-out .,$(subst _,$(SPACE),$(firstword $(subst _--_,$(SPACE),$(subst $(SPACE),_,$(strip . $(MAKEFLAGS) .))))))
MF_FLAGS = $(filter-out -%,$(firstword $(MF_PRE))) $(filter -%,$(filter-out --%,$(MF_PRE)))
ifneq ($(filter check test test-full oklang-check release release-check,$(MAKECMDGOALS)),)
ifneq ($(findstring i,$(MF_FLAGS))$(findstring n,$(MF_FLAGS))$(findstring t,$(MF_FLAGS)),)
$(error refusing -i/-n/-t with check/test/release: results would not reflect a real build)
endif
endif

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

# --- stamps: rewritten (new mtime) only when their content changes ----------
# Content stamps hash each input group, so edits that keep or restore an old
# mtime still rebuild; a web-only edit leaves the library alone.
HASH := $(shell if command -v sha256sum >/dev/null 2>&1; then echo sha256sum; \
          elif command -v shasum >/dev/null 2>&1; then echo 'shasum -a 256'; else echo cksum; fi)
files = $(sort $(shell find $(1) -type f ! -name '.*' ! -name '*~' ! -name '\#*' 2>/dev/null))
STAMP_config  = $(BUILD_CONFIG)
STAMP_lib     = $(OBJS)
STAMP_hello   = $(EX_OBJS)
HASH_src      = $(call files,src include)
HASH_embed    = tools/embed.c
HASH_assets   = $(ASSET_FILES)
HASH_example  = $(call files,examples/hello -name '*.[ch]')
HASH_tests    = $(call files,tests -name '*.[ch]')
STAMPS        = $(B)/config.stamp $(B)/lib.stamp $(B)/hello.stamp $(B)/src.stamp \
                $(B)/embed.stamp $(B)/assets.stamp $(B)/example.stamp $(B)/tests.stamp
# Prevent GNU make 3.81 from removing pattern-rule stamps as intermediates.
.SECONDARY: $(STAMPS)
$(B)/%.stamp: FORCE
	@mkdir -p $(@D); t=$@.tmp.$$$$; { printf '%s\n' $(call sq,$(STAMP_$*)) && \
	$(if $(strip $(HASH_$*)),$(HASH) $(HASH_$*),:); } > $$t || { rm -f $$t; exit 1; }; \
	if cmp -s $$t $@; then rm -f $$t; else mv -f $$t $@; fi

# --- library ---------------------------------------------------------------
$(B)/obj/src/%.o: src/%.c $(B)/src.stamp $(B)/config.stamp
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(DEPFLAGS) -c $< -o $@

$(B)/libokcore.a: $(OBJS) $(B)/lib.stamp
	@test -n "$(OBJS)" || { echo "error: no src/*.c" >&2; exit 1; }
	@rm -f $@
	$(AR) rcs $@ $(OBJS)

# --- embed tool and generated assets ---------------------------------------
$(B)/ok-embed: tools/embed.c $(B)/embed.stamp $(B)/config.stamp
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(DEPFLAGS) -MT $@ -MF $@.d $(LDFLAGS) -o $@ tools/embed.c $(LDLIBS)

$(B)/assets.h: $(B)/ok-embed $(ASSET_FILES) $(B)/assets.stamp
	$(B)/ok-embed $(ASSETS) > $@.tmp.$$$$ || { rm -f $@.tmp.$$$$; exit 1; }; mv -f $@.tmp.$$$$ $@

# --- example and tests ------------------------------------------------------
$(B)/obj/hello/%.o: examples/hello/%.c $(B)/assets.h $(B)/src.stamp $(B)/example.stamp $(B)/config.stamp
	@mkdir -p $(@D)
	$(CC) $(ALL_CFLAGS) $(DEPFLAGS) -c $< -o $@

$(B)/hello: $(EX_OBJS) $(B)/libokcore.a $(B)/hello.stamp
	$(CC) -pthread $(LDFLAGS) -o $@ $(EX_OBJS) $(B)/libokcore.a $(LDLIBS)

$(B)/test_%: tests/test_%.c $(B)/libokcore.a $(B)/src.stamp $(B)/tests.stamp $(B)/config.stamp
	$(CC) $(ALL_CFLAGS) $(DEPFLAGS) -MT $@ -MF $@.d $(LDFLAGS) -o $@ $< $(B)/libokcore.a $(LDLIBS)

# The embeddable HTTP subset built as a vendoring project builds it (docs/http.md):
# only include/ok/http.h + src/ok_web.c (+ private header src/ok_http_head.h),
# strict warnings as errors, no ok.h, no libokcore.a, no -pthread, no POSIX
# feature macros. Overrides the rule above.
VENDOR_CFLAGS = -std=c11 -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes \
                -Wmissing-prototypes -Wvla -Werror
$(B)/test_http_vendor: tests/test_http_vendor.c tests/test_http_embed.c src/ok_web.c src/ok_http_head.h include/ok/http.h \
                       $(B)/src.stamp $(B)/tests.stamp $(B)/config.stamp
	$(CC) $(VENDOR_CFLAGS) $(PREFIX_MAP) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MT $@ -MF $@.d $(LDFLAGS) \
	  -o $@ tests/test_http_vendor.c src/ok_web.c $(LDLIBS)

# The front subset built as a vendoring project builds it (docs/front.md): only
# include/ok/front.h + src/ok_front.c (+ private header src/ok_http_head.h),
# the same strict warnings as errors, -pthread, no libokcore.a, no feature-test
# macros on the command line.
$(B)/test_front_vendor: tests/test_front_vendor.c src/ok_front.c src/ok_http_head.h include/ok/front.h \
                        $(B)/src.stamp $(B)/tests.stamp $(B)/config.stamp
	$(CC) $(VENDOR_CFLAGS) -pthread $(PREFIX_MAP) $(CPPFLAGS) $(CFLAGS) $(DEPFLAGS) -MT $@ -MF $@.d $(LDFLAGS) \
	  -o $@ tests/test_front_vendor.c src/ok_front.c $(LDLIBS)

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

# Copy the embeddable HTTP files (+ LICENSE, VERSION, SHA256SUMS) into DEST.
vendor-http:
	@case $(call sq,$(DEST)) in /*) ;; *) echo "usage: make vendor-http DEST=/absolute/dir" >&2; exit 2;; esac
	@sh tools/sdk.sh vendor-http . $(call sq,$(DEST))

# --- OkLang (opt-in; canonical home in oklang/) ------------------------------
oklang: sdk
	$(MAKE) -C oklang CC=$(call sq,$(CC)) ok ok-opt
	$(MAKE) -C oklang/okcore CC=$(call sq,$(CC)) OKCORE_SDK=$(call sq,$(CURDIR)/$(B)/sdk) app inventory

oklang-check: oklang
	$(MAKE) -C oklang CC=$(call sq,$(CC)) test
	(cd oklang && CC=$(call sq,$(CC)) sh platform/test.sh)
	(cd oklang && sh demo/test.sh)
	$(MAKE) -C oklang/okcore CC=$(call sq,$(CC)) OKCORE_SDK=$(call sq,$(CURDIR)/$(B)/sdk) test
	$(MAKE) -C oklang/okcore CC=$(call sq,$(CC)) OK=../ok-opt BUILD_DIR=../build/okcore-opt OKCORE_SDK=$(call sq,$(CURDIR)/$(B)/sdk) test

# --- Release (per-user offline SDK + OkLang compiler + adapters) ------------
OKCORE_HOME    ?= $(if $(strip $(HOME)),$(if $(filter /,$(HOME)),,$(patsubst %/,%,$(HOME)))/.local/share/okcore,)
OKCORE_RELEASE ?= $(if $(strip $(OKCORE_HOME)),$(OKCORE_HOME)/current,)

release: $(B)/libokcore.a $(B)/ok-embed $(B)/assets.h
	@CC=$(call sq,$(CC)) \
	 OKLANG_CFLAGS=$(call sq,$(OKLANG_CFLAGS)) \
	 LDFLAGS=$(call sq,$(LDFLAGS)) \
	 LDLIBS=$(call sq,$(LDLIBS)) \
	 OKCORE_HOME=$(call sq,$(OKCORE_HOME)) \
	 RELEASE_ID=$(call sq,$(RELEASE_ID)) \
	 sh tools/release.sh publish $(call sq,$(VERSION))

release-verify:
	@sh tools/release.sh verify $(call sq,$(OKCORE_RELEASE))

release-check:
	@MAKE=$(call sq,$(MAKE)) CC=$(call sq,$(CC)) sh tests/test_release.sh

clean:
	rm -rf $(B)

help:
	@echo 'make            build/libokcore.a build/ok-embed build/hello'
	@echo 'make run        run build/hello  (PORT=N -> --port N, ARGS=...)'
	@echo 'make tests      build C unit test binaries (build/test_*)'
	@echo 'make check-plan read-only: which suites would run and why'
	@echo 'make check      run only suites whose inputs changed since last pass'
	@echo 'make test       run all suites unconditionally (alias: test-full)'
	@echo 'make sdk        stage build/sdk (version $(VERSION) = OK_VERSION in include/ok/ok.h)'
	@echo 'make vendor-http DEST=/abs/dir  copy ok/http.h + src/ok_web.c + src/ok_http_head.h + LICENSE (docs/http.md)'
	@echo 'make oklang     opt-in: stage SDK and build oklang/ (ok, ok-opt, okcore examples)'
	@echo 'make oklang-check opt-in: run oklang default/optimized, platform, demo and okcore SDK checks'
	@echo 'make release    publish native SDK + OkLang compiler/adapters to OKCORE_HOME (default: ~/.local/share/okcore)'
	@echo 'make release-verify  verify OKCORE_RELEASE (default: OKCORE_HOME/current)'
	@echo 'make release-check   run isolated release smoke tests (temporary OKCORE_HOME)'
	@echo 'make clean      remove build/'

-include $(wildcard $(B)/*.d $(B)/obj/*/*.d)

FORCE:
.PHONY: all tests run check-plan check test test-full sdk vendor-http oklang oklang-check release release-verify release-check clean help FORCE
.SUFFIXES:
.DELETE_ON_ERROR:
