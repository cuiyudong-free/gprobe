#!/bin/bash
# E2E runner for maca_host_map_test (terminal 1: syscall-server + loader).
#
# LD_LIBRARY_PATH is mandatory: gprobe is built with /opt/gcc-12/bin/g++, so the
# preloaded library needs GLIBCXX_3.4.30, which the system libstdc++.so.6 (GCC
# 11) does not provide.
#
# LD_PRELOAD is attached to the loader only, via `env` at the end of the chain:
# the syscall-server constructor ends with unsetenv("LD_PRELOAD"), so exporting
# it for the whole script would be wiped by any wrapper.
#
# GPROBE_MAP_GPU_THREAD_COUNT sizes the per-thread buffer of the
# BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP (1502) maps. It must be >= the number of GPU
# threads of vec_add.maca (1 x 10 = 10); 16 leaves a little head room.
#
# Usage: run_server.sh <seconds-to-run>
set -u
DUR=${1:-30}
cd "$(dirname "$0")/../../.." || exit 1
REPO=$PWD

SERVER_SO="$REPO/build/runtime/syscall-server/libgprobe-syscall-server.so"

export LD_LIBRARY_PATH=/opt/maca/lib:/opt/gcc-12/lib64:/opt/llvm-15/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export GPROBE_LOG_OUTPUT=console
export GPROBE_MAP_GPU_THREAD_COUNT="${GPROBE_MAP_GPU_THREAD_COUNT:-16}"

exec timeout --signal=INT "$DUR" \
        env LD_PRELOAD="$SERVER_SO" \
        ./example/gpu/maca_host_map_test/maca_host_map_test
