# ==============================================================================
# KernelSim Project Makefile
# ==============================================================================

# ==============================================================================
# Compiler and Flags
# ==============================================================================
CC                := gcc
CFLAGS            := -Wall -Wextra -pedantic -std=c11 -D_POSIX_C_SOURCE=200809L -Isrc
LOCAL_SCOPE       ?= 1
GLOBAL_WALL_CLOCK ?= 1
LOCAL_SOFT_FLOOR  ?= 4

# ==============================================================================
# Directory Structure
# ==============================================================================
BIN_DIR      := bin
BENCH_DIR    := $(BIN_DIR)/bench
MOCK_DIR     := $(BIN_DIR)/mocks
BUILD_DIR    := build
OUT_DIR      := out
TEST_DIR     := tests
TEST_BIN_DIR := $(BIN_DIR)/tests

# ==============================================================================
# Source and Object Files (KernelSim)
# ==============================================================================
KERNEL_SOURCES := \
	src/main.c \
	src/core/kernelsim.c \
	src/core/memory.c \
	src/ipc/pipes.c \
	src/utils/queue.c \
	src/utils/debug.c

KERNEL_OBJECTS := $(KERNEL_SOURCES:src/%.c=$(BUILD_DIR)/%.o)

# ==============================================================================
# Default and Policy Targets
# ==============================================================================
.PHONY: all local global benchmark mock_env clean clean_out help

all: $(BIN_DIR)/kernel $(BIN_DIR)/child $(BIN_DIR)/intercontroller

local:
	@rm -f $(BUILD_DIR)/core/memory.o $(BUILD_DIR)/core/kernelsim.o
	@$(MAKE) --no-print-directory all \
		LOCAL_SCOPE=1 \
		GLOBAL_WALL_CLOCK=$(GLOBAL_WALL_CLOCK) \
		LOCAL_SOFT_FLOOR=$(LOCAL_SOFT_FLOOR)

global:
	@rm -f $(BUILD_DIR)/core/memory.o $(BUILD_DIR)/core/kernelsim.o
	@$(MAKE) --no-print-directory all \
		LOCAL_SCOPE=0 \
		GLOBAL_WALL_CLOCK=$(GLOBAL_WALL_CLOCK) \
		LOCAL_SOFT_FLOOR=$(LOCAL_SOFT_FLOOR)

# ==============================================================================
# Main Build Rules
# ==============================================================================
$(BIN_DIR)/kernel: $(KERNEL_OBJECTS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@

$(BIN_DIR)/child: $(BUILD_DIR)/process/child.o
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@

$(BIN_DIR)/intercontroller: $(BUILD_DIR)/ipc/intercontroller.o
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@

$(BUILD_DIR)/core/memory.o: src/core/memory.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) \
		-DLOCAL_SCOPE=$(LOCAL_SCOPE) \
		-DGLOBAL_WALL_CLOCK=$(GLOBAL_WALL_CLOCK) \
		-DLOCAL_SOFT_FLOOR=$(LOCAL_SOFT_FLOOR) \
		-c $< -o $@

$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# ==============================================================================
# Benchmark Suite (Local vs Global Comparison)
# ==============================================================================
BENCH_FLAGS := $(CFLAGS) -DBENCHMARK \
	-DGLOBAL_WALL_CLOCK=$(GLOBAL_WALL_CLOCK) \
	-DLOCAL_SOFT_FLOOR=$(LOCAL_SOFT_FLOOR) \
	-DCHILD_BIN=\"./$(BENCH_DIR)/child\" \
	-DCONTROLLER_BIN=\"./$(BENCH_DIR)/intercontroller\"

benchmark:
	@mkdir -p $(BENCH_DIR) $(OUT_DIR)
	@echo "=== Compiling Benchmark Binaries (WALL_CLOCK=$(GLOBAL_WALL_CLOCK) | SOFT_FLOOR=$(LOCAL_SOFT_FLOOR)) ==="
	$(CC) $(BENCH_FLAGS) src/process/child.c -o $(BENCH_DIR)/child
	$(CC) $(BENCH_FLAGS) src/ipc/intercontroller.c -o $(BENCH_DIR)/intercontroller
	$(CC) $(BENCH_FLAGS) -DLOCAL_SCOPE=1 $(KERNEL_SOURCES) -o $(BENCH_DIR)/kernel_local
	$(CC) $(BENCH_FLAGS) -DLOCAL_SCOPE=0 $(KERNEL_SOURCES) -o $(BENCH_DIR)/kernel_global
	@BENCH_FILE="$(OUT_DIR)/benchmark_$$(date +%Y%m%d_%H%M%S).txt"; \
	echo "=== KernelSim Benchmark (NRU Local vs Global) ===" > "$$BENCH_FILE"; \
	echo "Config: GLOBAL_WALL_CLOCK=$(GLOBAL_WALL_CLOCK) | LOCAL_SOFT_FLOOR=$(LOCAL_SOFT_FLOOR)" >> "$$BENCH_FILE"; \
	for i in 1 2 3; do \
		echo "-> Running RUN $$i - POLICY: LOCAL..."; \
		echo "" >> "$$BENCH_FILE"; \
		echo ">>> RUN $$i - POLICY: LOCAL <<<" >> "$$BENCH_FILE"; \
		./$(BENCH_DIR)/kernel_local >> "$$BENCH_FILE"; \
		echo "-> Running RUN $$i - POLICY: GLOBAL..."; \
		echo "" >> "$$BENCH_FILE"; \
		echo ">>> RUN $$i - POLICY: GLOBAL <<<" >> "$$BENCH_FILE"; \
		./$(BENCH_DIR)/kernel_global >> "$$BENCH_FILE"; \
	done; \
	echo "=== Benchmark Completed: Results saved to $$BENCH_FILE ==="; \
	cat "$$BENCH_FILE"

# ==============================================================================
# Mock Integration Environment
# ==============================================================================
MOCK_KERNEL_SOURCES := \
	tests/mocks/mock_main.c \
	src/core/kernelsim.c \
	src/core/memory.c \
	src/ipc/pipes.c \
	src/utils/queue.c \
	src/utils/debug.c

MOCK_FLAGS := $(CFLAGS) \
	-DLOCAL_SCOPE=$(LOCAL_SCOPE) \
	-DGLOBAL_WALL_CLOCK=$(GLOBAL_WALL_CLOCK) \
	-DLOCAL_SOFT_FLOOR=$(LOCAL_SOFT_FLOOR) \
	-DCHILD_BIN=\"./$(MOCK_DIR)/child\" \
	-DCONTROLLER_BIN=\"./$(MOCK_DIR)/intercontroller\"

mock_env:
	@mkdir -p $(MOCK_DIR)
	@echo "=== Building Mock Integration Environment (LOCAL_SCOPE=$(LOCAL_SCOPE)) ==="
	$(CC) $(CFLAGS) tests/mocks/mock_child.c -o $(MOCK_DIR)/child
	$(CC) $(CFLAGS) tests/mocks/mock_intercontroller.c -o $(MOCK_DIR)/intercontroller
	$(CC) $(MOCK_FLAGS) $(MOCK_KERNEL_SOURCES) -o $(MOCK_DIR)/kernel
	@echo "Mock binaries ready. Run directly with: ./$(MOCK_DIR)/kernel"

# ==============================================================================
# Testing Suite
# ==============================================================================
.PHONY: test_intercontroller test_pipes test_queues test_child test_all

$(TEST_BIN_DIR)/test_intercontroller: tests/suites/test_intercontroller.c $(BIN_DIR)/intercontroller
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< -o $@

test_intercontroller: $(TEST_BIN_DIR)/test_intercontroller
	./$<

$(TEST_BIN_DIR)/test_pipes: tests/suites/test_pipes.c src/ipc/pipes.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@

test_pipes: $(TEST_BIN_DIR)/test_pipes
	./$<

$(TEST_BIN_DIR)/test_queues: tests/suites/test_queues.c src/utils/queue.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $^ -o $@

test_queues: $(TEST_BIN_DIR)/test_queues
	./$<

$(TEST_BIN_DIR)/test_child: tests/suites/test_child.c $(BIN_DIR)/child
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< -o $@

test_child: $(TEST_BIN_DIR)/test_child
	./$<

test_all: test_queues test_pipes test_intercontroller test_child

# ==============================================================================
# Cleanup and Utilities
# ==============================================================================
clean:
	rm -rf $(BUILD_DIR) $(BIN_DIR)

clean_out:
	rm -rf $(OUT_DIR)

help:
	@echo "KernelSim Build System - Available commands:"
	@echo "  make / make local       - Builds simulator with NRU Local replacement policy"
	@echo "  make global             - Builds simulator with NRU Global replacement policy"
	@echo "  ./run.sh [local|global] - Compiles and runs interactively with CTRL-Z support"
	@echo "  make benchmark          - Runs 3x Local vs Global benchmark into $(OUT_DIR)/"
	@echo "  make mock_env           - Builds isolated mock binaries into $(MOCK_DIR)/"
	@echo "  make test_all           - Compiles and runs all unit test suites"
	@echo "  make clean              - Removes build artifacts and binaries (keeps $(OUT_DIR)/)"
	@echo "  make clean_out          - Removes saved benchmark outputs in $(OUT_DIR)/"
	