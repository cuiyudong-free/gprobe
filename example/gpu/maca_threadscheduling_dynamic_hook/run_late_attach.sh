#!/bin/bash
# E2E runner for maca_threadscheduling_dynamic_hook, Option B (late attach):
# start vec_add WITHOUT LD_PRELOAD, let it run, then inject the agent with
# `gprobe trace` while the kernel loop is already running.
#
# Unlike the CUDA dynamic-hook example, MACA does not extract PTX from the
# running binary (no cuobjdump step): the MACA backend instruments at the
# LLVM IR level, so the injected agent needs GPROBE_MACA_SOURCE (plus the
# pipeline helper / trampoline paths) in the TARGET's environment. That is
# why vec_add is started with those variables exported even though it is
# not preloaded.
#
# GPROBE_ALLOW_PTRACE=1 makes vec_add call prctl(PR_SET_PTRACER,
# PR_SET_PTRACER_ANY) so injection works under yama ptrace_scope=1. Only
# enable it in isolated environments.
#
# Usage: run_late_attach.sh <seconds-to-trace> [num_blocks] [threads_per_block]
set -u
DUR=${1:-30}
shift || true
cd "$(dirname "$0")/../../.." || exit 1
REPO=$PWD

export LD_LIBRARY_PATH=/opt/maca/lib:/opt/gcc-12/lib64:/opt/llvm-15/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export SPDLOG_LEVEL=info
export GPROBE_LOG_OUTPUT=console
export GPROBE_MAP_GPU_THREAD_COUNT="${GPROBE_MAP_GPU_THREAD_COUNT:-16384}"
export GPROBE_MACA_SOURCE="$REPO/example/gpu/maca_threadscheduling_dynamic_hook/vec_add.maca"
export GPROBE_MACA_PIPELINE_HELPER="${GPROBE_MACA_PIPELINE_HELPER:-$REPO/build/cli/maca-pipeline-helper}"
export GPROBE_MACA_HELPER_PATH="${GPROBE_MACA_HELPER_PATH:-$REPO/attach/maca_attach_impl/trampoline/default_trampoline.maca}"
export GPROBE_ALLOW_PTRACE=1

# Start the target with no agent preloaded. A background child of a
# non-interactive shell inherits SIGINT/SIGQUIT set to SIG_IGN, so the
# cleanup below must use SIGTERM (not SIGINT) to stop it.
./example/gpu/maca_threadscheduling_dynamic_hook/vec_add "$@" &
TARGET_PID=$!
trap 'kill -TERM "$TARGET_PID" 2>/dev/null' EXIT

# Let the kernel loop run for a while before attaching.
sleep 5

# gprobe trace spawns the loader with the syscall-server preloaded and
# injects the agent into the running target via Frida.
timeout --signal=INT "$DUR" \
	./build/tools/cli/gprobe trace --pid "$TARGET_PID" --auto-refresh-ms 500 \
	./example/gpu/maca_threadscheduling_dynamic_hook/maca_threadscheduling_dynamic_hook
RC=$?

# SIGINT is ignored by the background target (see above); use SIGTERM and
# fall back to SIGKILL so the script never blocks on `wait`.
kill -TERM "$TARGET_PID" 2>/dev/null
for _ in 1 2 3 4 5; do
	kill -0 "$TARGET_PID" 2>/dev/null || break
	sleep 1
done
kill -KILL "$TARGET_PID" 2>/dev/null
wait "$TARGET_PID" 2>/dev/null
trap - EXIT
exit $RC
