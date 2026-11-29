# ==============================================================================
# KernelSim Project Makefile
# ==============================================================================

# ==============================================================================
# Compiler and Flags
# ==============================================================================
CC          := gcc
CFLAGS      := -Wall -Wextra -pedantic -std=c11 -D_POSIX_C_SOURCE=200809L -Isrc
LOCAL_SCOPE ?= 1

# ==============================================================================
# Directory Structure
# ==============================================================================
BIN_DIR      := bin
BENCH_DIR    := $(BIN_DIR)/bench
BUILD_DIR    := build
TEST_DIR     := tests
TEST_BIN_DIR := $(BIN_DIR)/tests
BENCH_OUT    := benchmark_results.txt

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
.PHONY: all local global benchmark clean help

all: $(BIN_DIR)/kernel $(BIN_DIR)/child $(BIN_DIR)/intercontroller

local:
	@rm -f $(BUILD_DIR)/core/memory.o $(BUILD_DIR)/core/kernelsim.o
	@$(MAKE) --no-print-directory all LOCAL_SCOPE=1

global:
	@rm -f $(BUILD_DIR)/core/memory.o $(BUILD_DIR)/core/kernelsim.o
	@$(MAKE) --no-print-directory all LOCAL_SCOPE=0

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
	$(CC) $(CFLAGS) -DLOCAL_SCOPE=$(LOCAL_SCOPE) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# ==============================================================================
# Benchmark Suite (Local vs Global Comparison)
# ==============================================================================
BENCH_FLAGS := $(CFLAGS) -DBENCHMARK \
	-DCHILD_BIN=\"./$(BENCH_DIR)/child\" \
	-DCONTROLLER_BIN=\"./$(BENCH_DIR)/intercontroller\"

benchmark:
	@mkdir -p $(BENCH_DIR)
	@echo "=== Compiling Benchmark Binaries (NRU Local vs Global) ==="
	$(CC) $(BENCH_FLAGS) src/process/child.c -o $(BENCH_DIR)/child
	$(CC) $(BENCH_FLAGS) src/ipc/intercontroller.c -o $(BENCH_DIR)/intercontroller
	$(CC) $(BENCH_FLAGS) -DLOCAL_SCOPE=1 $(KERNEL_SOURCES) -o $(BENCH_DIR)/kernel_local
	$(CC) $(BENCH_FLAGS) -DLOCAL_SCOPE=0 $(KERNEL_SOURCES) -o $(BENCH_DIR)/kernel_global
	@echo "=== KernelSim Virtual Memory Benchmark (NRU Local vs Global) ===" > $(BENCH_OUT)
	@for i in 1 2 3; do \
		echo "" >> $(BENCH_OUT); \
		echo ">>> RUN $$i - POLICY: LOCAL <<<" >> $(BENCH_OUT); \
		./$(BENCH_DIR)/kernel_local >> $(BENCH_OUT); \
		echo "" >> $(BENCH_OUT); \
		echo ">>> RUN $$i - POLICY: GLOBAL <<<" >> $(BENCH_OUT); \
		./$(BENCH_DIR)/kernel_global >> $(BENCH_OUT); \
	done
	@echo "=== Benchmark Completed: Results saved to $(BENCH_OUT) ==="
	@cat $(BENCH_OUT)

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
	rm -rf $(BUILD_DIR) $(BIN_DIR) $(BENCH_OUT)

help:
	@echo "KernelSim Build System - Available commands:"
	@echo "  make / make local    - Builds simulator with NRU Local replacement policy"
	@echo "  make global          - Builds simulator with NRU Global replacement policy"
	@echo "  ./run.sh [local|global] - Compiles and runs interactively with CTRL-Z support"
	@echo "  make benchmark       - Runs 3x Local vs Global benchmark into $(BENCH_OUT)"
	@echo "  make test_all        - Compiles and runs all unit test suites"
	@echo "  make clean           - Removes all build artifacts and binaries"
	