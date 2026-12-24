# Standalone Makefile for okcore/ (Linux OkCore platform adapter, app and tests).
#
# Pluggable variables (no vendor binaries tracked in this repository):
#   OK         - path to the OkLang v0.7 compiler binary (default: ../ok)
#   OKCORE_SDK - path to a staged or unpacked OkCore 0.6.0 C SDK directory
#                (default: ../../build/sdk, staged by root `make sdk`;
#                contains include/ok/{ok,jobs}.h and lib/libokcore.a)
#   BUILD_DIR  - directory for generated C/headers and compiled binaries
#                (default: ../build/okcore, ignored by oklang/.gitignore)

CC         ?= cc
CFLAGS     ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
OK         ?= ../ok
OKCORE_SDK ?= ../../build/sdk
BUILD_DIR  ?= ../build/okcore
PLATFORM    = ../platform

# GCC 14 to 16 can drop a bounds test (GCC PR 126313, see "GCC 14 to 16" in ../GUIDE.md). The emitted C has a block against
# that. The C around it has none, so GCC gets both options for all C here, whatever CFLAGS says.
GCC_WRAPV := $(shell $(CC) -dM -E -x c /dev/null 2>/dev/null | awk '/define __(clang__|INTEL_COMPILER) / { other = 1 } /define __GNUC__ / { v = $$3 } END { if (!other && v >= 14) print "-fwrapv -fwrapv-pointer" }')
override CFLAGS += $(GCC_WRAPV)

OK_INC      = $(OKCORE_SDK)/include
OK_LIB      = $(OKCORE_SDK)/lib/libokcore.a
COMMON_CFL  = $(CFLAGS) -D_POSIX_C_SOURCE=200809L -pthread -I. -I$(PLATFORM) -I$(BUILD_DIR) -I$(OK_INC)

APP_BIN     = $(BUILD_DIR)/okcore-app
UNIT_BIN    = $(BUILD_DIR)/test_adapter
TRAP_BIN    = $(BUILD_DIR)/test_app_trap
INV_BIN     = $(BUILD_DIR)/inventory-app
COMPOSE_BIN = $(BUILD_DIR)/test_compose
OK_GEN_H    = $(BUILD_DIR)/okcore_gen.h
APP_GEN_H   = $(BUILD_DIR)/app_gen.h
APP_GEN_C   = $(BUILD_DIR)/app_gen.c
SCOPE_GEN_H = $(BUILD_DIR)/test_scopes_gen.h
SCOPE_GEN_C = $(BUILD_DIR)/test_scopes_gen.c
TRAP_GEN_H  = $(BUILD_DIR)/test_app_trap_gen.h
TRAP_GEN_C  = $(BUILD_DIR)/test_app_trap_gen.c

# The adapter, and what a program that also uses `plat_*` functions adds.
ADAPTER     = $(BUILD_DIR)/okcore_platform.o $(BUILD_DIR)/ok_platform.o
PLAT_HOST   = $(BUILD_DIR)/ok_platform_host.o

.PHONY: all check-deps app inventory test test-unit test-integration test-compose clean

all: app

check-deps:
	@test -x "$(OK)" || { echo "error: OkLang compiler not found at OK=$(OK) (run 'make -C .. ok' or 'make oklang' at repo root)" >&2; exit 1; }
	@test -f "$(OK_INC)/ok/ok.h" && test -f "$(OK_INC)/ok/jobs.h" && test -f "$(OK_LIB)" || \
	  { echo "error: OkCore SDK not found at OKCORE_SDK=$(OKCORE_SDK) (run 'make sdk' at repo root or set OKCORE_SDK=...)" >&2; exit 1; }

$(OK):
	@echo "error: OkLang compiler not found at OK=$(OK) (run 'make -C .. ok' or 'make oklang' at repo root)" >&2; exit 1

$(OK_INC)/ok/ok.h $(OK_INC)/ok/jobs.h $(OK_LIB):
	@echo "error: OkCore SDK not found at OKCORE_SDK=$(OKCORE_SDK) (run 'make sdk' at repo root or set OKCORE_SDK=...)" >&2; exit 1

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(OK_GEN_H): okcore.ok $(OK) | $(BUILD_DIR) check-deps
	"$(OK)" check okcore.ok >/dev/null
	"$(OK)" header okcore.ok > $@.tmp && mv -f $@.tmp $@

$(APP_GEN_H): app.ok okcore.ok $(OK) | $(BUILD_DIR) check-deps
	"$(OK)" check app.ok >/dev/null
	"$(OK)" header app.ok > $@.tmp && mv -f $@.tmp $@

$(APP_GEN_C): app.ok okcore.ok $(OK) | $(BUILD_DIR) check-deps
	"$(OK)" emit app.ok > $@.tmp && mv -f $@.tmp $@

$(BUILD_DIR)/okcore_platform.o: okcore_platform.c okcore_platform.h $(PLATFORM)/ok_platform.h $(OK_GEN_H) $(OK_INC)/ok/ok.h $(OK_INC)/ok/jobs.h
	$(CC) $(COMMON_CFL) -c okcore_platform.c -o $@

$(BUILD_DIR)/ok_platform.o: $(PLATFORM)/ok_platform.c $(PLATFORM)/ok_platform.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $(PLATFORM)/ok_platform.c -o $@

$(BUILD_DIR)/ok_plat_gen.h: $(PLATFORM)/ok_plat.ok $(OK) | $(BUILD_DIR) check-deps
	"$(OK)" header $(PLATFORM)/ok_plat.ok > $@.tmp && mv -f $@.tmp $@

$(PLAT_HOST): $(PLATFORM)/ok_platform_host.c $(PLATFORM)/ok_platform.h $(BUILD_DIR)/ok_plat_gen.h
	$(CC) $(CFLAGS) -I$(PLATFORM) -include $(BUILD_DIR)/ok_plat_gen.h -c $(PLATFORM)/ok_platform_host.c -o $@

$(BUILD_DIR)/app_gen.o: $(APP_GEN_C) $(APP_GEN_H)
	$(CC) $(CFLAGS) -DOK_NO_MAIN -include $(APP_GEN_H) -c $(APP_GEN_C) -o $@

$(BUILD_DIR)/main.o: main.c okcore_platform.h $(APP_GEN_H)
	$(CC) $(COMMON_CFL) -c main.c -o $@

$(APP_BIN): $(BUILD_DIR)/main.o $(ADAPTER) $(BUILD_DIR)/app_gen.o $(OK_LIB) | check-deps
	$(CC) $(COMMON_CFL) $(BUILD_DIR)/main.o $(ADAPTER) $(BUILD_DIR)/app_gen.o "$(OK_LIB)" -o $@

app: $(APP_BIN)

# Stage sibling modules once in $(BUILD_DIR) (parallel-make safe).
$(BUILD_DIR)/okcore.ok: okcore.ok | $(BUILD_DIR)
	cp okcore.ok $@

$(BUILD_DIR)/test_scopes.ok: tests/test_scopes.ok | $(BUILD_DIR)
	cp tests/test_scopes.ok $@

$(BUILD_DIR)/test_app_trap.ok: tests/test_app_trap.ok | $(BUILD_DIR)
	cp tests/test_app_trap.ok $@

# Unit/contract test binary: uses `test_scopes.ok` via `use okcore;`.
$(SCOPE_GEN_H): $(BUILD_DIR)/test_scopes.ok $(BUILD_DIR)/okcore.ok $(OK) | check-deps
	"$(OK)" check $(BUILD_DIR)/test_scopes.ok >/dev/null
	"$(OK)" header $(BUILD_DIR)/test_scopes.ok > $@.tmp && mv -f $@.tmp $@

$(SCOPE_GEN_C): $(BUILD_DIR)/test_scopes.ok $(BUILD_DIR)/okcore.ok $(OK) | check-deps
	"$(OK)" emit $(BUILD_DIR)/test_scopes.ok > $@.tmp && mv -f $@.tmp $@

$(BUILD_DIR)/test_scopes_gen.o: $(SCOPE_GEN_C) $(SCOPE_GEN_H)
	$(CC) $(CFLAGS) -DOK_NO_MAIN -include $(SCOPE_GEN_H) -c $(SCOPE_GEN_C) -o $@

$(UNIT_BIN): tests/test_adapter.c $(ADAPTER) $(BUILD_DIR)/test_scopes_gen.o $(SCOPE_GEN_H) $(OK_LIB) | check-deps
	$(CC) $(COMMON_CFL) -I$(BUILD_DIR) tests/test_adapter.c $(ADAPTER) $(BUILD_DIR)/test_scopes_gen.o "$(OK_LIB)" -o $@

# Live APP-scope trap cleanup test binary.
$(TRAP_GEN_H): $(BUILD_DIR)/test_app_trap.ok $(BUILD_DIR)/okcore.ok $(OK) | check-deps
	"$(OK)" check $(BUILD_DIR)/test_app_trap.ok >/dev/null
	"$(OK)" header $(BUILD_DIR)/test_app_trap.ok > $@.tmp && mv -f $@.tmp $@

$(TRAP_GEN_C): $(BUILD_DIR)/test_app_trap.ok $(BUILD_DIR)/okcore.ok $(OK) | check-deps
	"$(OK)" emit $(BUILD_DIR)/test_app_trap.ok > $@.tmp && mv -f $@.tmp $@

$(BUILD_DIR)/test_app_trap_gen.o: $(TRAP_GEN_C) $(TRAP_GEN_H)
	$(CC) $(CFLAGS) -DOK_NO_MAIN -include $(TRAP_GEN_H) -c $(TRAP_GEN_C) -o $@

$(TRAP_BIN): tests/test_app_trap.c $(ADAPTER) $(BUILD_DIR)/test_app_trap_gen.o $(TRAP_GEN_H) $(OK_LIB) | check-deps
	$(CC) $(COMMON_CFL) -I$(BUILD_DIR) tests/test_app_trap.c $(ADAPTER) $(BUILD_DIR)/test_app_trap_gen.o "$(OK_LIB)" -o $@

# okcore and platform/ in one program. `use` finds modules only next to the root
# file, so both declaration modules are staged beside it.
$(BUILD_DIR)/ok_plat.ok: $(PLATFORM)/ok_plat.ok | $(BUILD_DIR)
	cp $(PLATFORM)/ok_plat.ok $@

$(BUILD_DIR)/inventory.ok: inventory.ok | $(BUILD_DIR)
	cp inventory.ok $@

$(BUILD_DIR)/test_compose.ok: tests/test_compose.ok | $(BUILD_DIR)
	cp tests/test_compose.ok $@

$(INV_BIN) $(COMPOSE_BIN): $(BUILD_DIR)/%: $(BUILD_DIR)/%_gen.o $(BUILD_DIR)/main.o $(ADAPTER) $(PLAT_HOST) $(OK_LIB) | check-deps
	$(CC) $(COMMON_CFL) $(filter-out $(OK_LIB),$^) "$(OK_LIB)" -o $@

$(BUILD_DIR)/inventory-app_gen.o: $(BUILD_DIR)/inventory.ok
$(BUILD_DIR)/test_compose_gen.o: $(BUILD_DIR)/test_compose.ok
$(BUILD_DIR)/inventory-app_gen.o $(BUILD_DIR)/test_compose_gen.o: $(BUILD_DIR)/okcore.ok $(BUILD_DIR)/ok_plat.ok $(OK) | check-deps
	"$(OK)" header $(filter-out %/okcore.ok %/ok_plat.ok,$(filter %.ok,$^)) > $(@:.o=.h)
	"$(OK)" emit $(filter-out %/okcore.ok %/ok_plat.ok,$(filter %.ok,$^)) > $(@:.o=.c)
	$(CC) $(CFLAGS) -DOK_NO_MAIN -include $(@:.o=.h) -c $(@:.o=.c) -o $@

inventory: $(INV_BIN)

test-compose: $(INV_BIN) $(COMPOSE_BIN)
	python3 tests/test_compose.py "$(INV_BIN)" "$(COMPOSE_BIN)"

test-unit: $(UNIT_BIN) $(TRAP_BIN)
	$(UNIT_BIN)
	$(TRAP_BIN)

test-integration: $(APP_BIN)
	python3 tests/test_integration.py --binary "$(APP_BIN)"

test: test-unit test-integration test-compose

clean:
	rm -rf $(BUILD_DIR)
