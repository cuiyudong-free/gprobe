#!/bin/bash
# E2E runner for maca_kernel_trace (terminal 1: syscall-server + loader).
#
# LD_LIBRARY_PATH is mandatory: gprobe is built with /opt/gcc-12/bin/g++, so the
# preloaded library needs GLIBCXX_3.4.30, which the system libstdc++.so.6 (GCC
# 11) does not provide.
#
# LD_PRELOAD is attached to the loader only, via `env` at the end of the chain:
# the syscall-server constructor ends with unsetenv("LD_PRELOAD"), so exporting
# it for the whole script would be wiped by any wrapper.
#
# GPROBE_MAP_GPU_THREAD_COUNT sizes the per-thread rings of the
# BPF_MAP_TYPE_GPU_RINGBUF_MAP. It must be >= gridDim.x * blockDim.x of
# vec_add.maca (32 * 128 = 4096); the default is only 1024 and the trampoline
# would drop events from thread ids beyond it.
#
# Usage: run_server.sh <seconds-to-run>
set -u
DUR=${1:-30}
cd "$(dirname "$0")/../../.." || exit 1
REPO=$PWD

SERVER_SO="$REPO/build/runtime/syscall-server/libgprobe-syscall-server.so"

export LD_LIBRARY_PATH=/opt/maca/lib:/opt/gcc-12/lib64:/opt/llvm-15/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export GPROBE_LOG_OUTPUT=console
export GPROBE_MAP_GPU_THREAD_COUNT="${GPROBE_MAP_GPU_THREAD_COUNT:-4096}"

exec timeout --signal=INT "$DUR" \
	env LD_PRELOAD="$SERVER_SO" \
	./example/gpu/maca_kernel_trace/maca_kernel_trace
