#!/usr/bin/env bash
# ==============================================================================
# Single-command interactive runner for KernelSim.
# Uses `exec` so KernelSim becomes the foreground process group leader,
# allowing CTRL-Z (SIGTSTP) pause/resume to work without being hijacked by make.
# ==============================================================================
set -e

POLICY="${1:-local}"

case "$POLICY" in
    local|global|all)
        make "$POLICY"
        ;;
    *)
        echo "Usage: ./run.sh [local|global]" >&2
        exit 1
        ;;
esac

exec ./bin/kernel
