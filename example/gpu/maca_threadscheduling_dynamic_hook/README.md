# MACA Thread Scheduling (Dynamic Hook) Example (`maca_threadscheduling_dynamic_hook`)

Dynamic-hook-friendly variant of `example/gpu/maca_threadscheduling/`, itself
the MetaX MACA port of `example/gpu/threadscheduling_dynamic_hook/` (CUDA).
It maps GPU threads to their execution units (workgroups, warps, lanes) and
adds the ability to start probing **after** the target application is already
running (late attach).

## Overview

The example consists of two components:

1. **Vector Addition MACA Application** (`vec_add`): repeatedly launches
   `vectorAdd` with a configurable grid, 4 x 64 threads by default (one full
   64-wide wavefront per block).

2. **eBPF MACA Probe** (`maca_threadscheduling_dynamic_hook`): attaches to
   `vectorAdd` and records, for every GPU thread, its workgroup, warp and lane.

Key difference from `maca_threadscheduling`: `vec_add` passes `N` as a kernel
argument (instead of `__constant__` memory). During late attach the agent loads
a freshly instrumented module whose constant globals are not populated by the
`mcMemcpyToSymbol` call that already happened at startup; kernel arguments are
forwarded by every launch, so the instrumented kernel still computes the
correct result. The mangled kprobe target therefore gains a trailing `i`:
`_Z9vectorAddPKfS0_Pfi`.

## GPU Hardware Concepts

| Concept | CUDA | MACA |
|---------|------|------|
| **SM (Streaming Multiprocessor)** | Physical SM, read with `%smid` | Not exposed by the device API; reported as `blockIdx.x` (workgroup id) |
| **Warp** | 32 threads in lockstep, `%warpid` | `threadIdx.x / warpSize` on a 64-wide wavefront |
| **Lane** | `%laneid`, 0-31 | `threadIdx.x % warpSize`, 0-63 |

Because MACA does not expose a physical SM id, `sm_id` below is the workgroup
id, not a hardware SM number.

## eBPF Helpers

The probe uses the same GPU helpers as the CUDA version; the MACA trampoline
(`attach/maca_attach_impl/trampoline/default_trampoline.maca`) implements
509-511 with the approximations above.

| Helper ID | Function | MACA implementation |
|-----------|----------|---------------------|
| 502 | `bpf_get_globaltimer()` | `clock64()` cycles, per-CU (not a wall clock) |
| 503 | `bpf_get_block_idx(x, y, z)` | `blockIdx.{x,y,z}` |
| 505 | `bpf_get_thread_idx(x, y, z)` | `threadIdx.{x,y,z}` |
| 509 | `bpf_get_sm_id()` | `blockIdx.x` (workgroup id) |
| 510 | `bpf_get_warp_id()` | `threadIdx.x / warpSize` |
| 511 | `bpf_get_lane_id()` | `threadIdx.x % warpSize` |

## Why the probe looks different from the CUDA one

The CUDA probe stores the mapping in a device-side hash map and maintains two
more hash maps for the SM and warp histograms, incrementing them with
`__sync_fetch_and_add()`. No MACA example exercises device-side hash maps, and
an atomic RMW would have to survive the eBPF -> LLVM IR -> mxcc path, so the
port keeps the approach proven by `maca_threadscheduling`:

- one slot per GPU thread in a `BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP` (`1502`),
  holding a `struct gpu_thread_info` (SM/warp/lane, block/thread indices,
  timestamp);
- the loader reads the whole slot array with a single
  `bpf_map_lookup_elem(key=0)` and builds the histograms on the host.

Threads never share a slot, so there are no atomics and no RPC. The report
layout is the same as the CUDA example.

## Building the Example

Configure gprobe with MACA support and build the runtime first:

```bash
cmake -B build -DGPROBE_ENABLE_MACA_ATTACH=ON \
      -DBUILD_LLVM_MACA_CLI=ON -DGPROBE_MACA_ROOT=/opt/maca \
      -DGPROBE_ENABLE_FRIDA=ON .
cmake --build build -j$(nproc)

# Build this example
make -C example/gpu/maca_threadscheduling_dynamic_hook
```

Requirements: MACA SDK at `/opt/maca` (`mxcc`), clang with BPF target, `libelf`.

## Running the Example

### Option A (Legacy): Preload at process start

Two terminals, both scripts from the repository root:

```bash
# Terminal 1 - syscall-server + loader
bash example/gpu/maca_threadscheduling_dynamic_hook/run_server.sh 30

# Terminal 2 - agent injected into vec_add
bash example/gpu/maca_threadscheduling_dynamic_hook/run_agent.sh 25
```

Optional arguments to `vec_add` (also accepted by `run_agent.sh` after the
duration):

- `num_blocks`: number of thread blocks (default: 4)
- `threads_per_block`: threads per block (default: 64)

Both scripts export `GPROBE_MAP_GPU_THREAD_COUNT=16384`, a capacity upper
bound for the per-thread buffer. If you change the launch shape, set the
variable on both sides — it must be at least `gridDim.x * blockDim.x`,
otherwise the trampoline warns and the per-thread write goes past the end of
the buffer:

```
WARNING: getGlobalThreadId(...) exceeds max_thread_count (...) of map ...
```

### Option B (Dynamic Attach): Start probing after the target has been running

This mode demonstrates "late attach":

- Start `vec_add` normally (no `LD_PRELOAD`)
- Let it run for ~5 seconds
- Start `gprobe trace`, which will:
  - Run the loader with `gprobe-syscall-server` injected
  - Dynamically inject `gprobe-agent` into the already running `vec_add`
    process via Frida
  - Discover links incrementally (`--auto-refresh-ms`) so load/attach ordering
    isn't fragile

The one-shot script does all of this:

```bash
bash example/gpu/maca_threadscheduling_dynamic_hook/run_late_attach.sh 30
```

Or manually, in two terminals:

```bash
# Terminal 1 - target, no preload. The MACA backend instruments at the LLVM
# IR level, so the injected agent needs the kernel source path in the
# TARGET's environment (there is no cuobjdump/PTX extraction on MACA).
export LD_LIBRARY_PATH=/opt/maca/lib:/opt/gcc-12/lib64:/opt/llvm-15/lib
export GPROBE_MAP_GPU_THREAD_COUNT=16384
export GPROBE_ALLOW_PTRACE=1
export GPROBE_MACA_SOURCE=$PWD/example/gpu/maca_threadscheduling_dynamic_hook/vec_add.maca
export GPROBE_MACA_PIPELINE_HELPER=$PWD/build/cli/maca-pipeline-helper
export GPROBE_MACA_HELPER_PATH=$PWD/attach/maca_attach_impl/trampoline/default_trampoline.maca
example/gpu/maca_threadscheduling_dynamic_hook/vec_add 4 64
```

```bash
# Terminal 2 - late attach (same LD_LIBRARY_PATH / GPROBE_MAP_GPU_THREAD_COUNT)
sudo GPROBE_LOG_OUTPUT=console ./build/tools/cli/gprobe trace --pidof vec_add \
  --auto-refresh-ms 500 \
  example/gpu/maca_threadscheduling_dynamic_hook/maca_threadscheduling_dynamic_hook
```

Notes:

- Requires `GPROBE_ENABLE_MACA_ATTACH=ON` and `GPROBE_ENABLE_FRIDA=ON` builds.
- Requires privileges for process injection (typically `sudo`).
- Some environments enforce ptrace restrictions (e.g. yama `ptrace_scope=1`).
  `vec_add` can opt in by setting `GPROBE_ALLOW_PTRACE=1`, which calls
  `prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY)` to allow injection. This makes
  the target ptraceable by **any** process; only enable it in CI or otherwise
  isolated environments.
- `gprobe trace` runs the loader as the target process `uid/gid` (even if
  `gprobe` itself runs under `sudo`), to avoid shared-memory permission
  issues.
- Unlike the CUDA variant, no `cuobjdump --extract-ptx` step is needed: the
  MACA agent recompiles `GPROBE_MACA_SOURCE` with the probe inserted and
  replaces the kernel launch in the running process. The source file must
  still exist at the path exported when the target started.

## Understanding the Output

### SM Utilization Histogram

Threads per workgroup id (`blockIdx.x`), default 4 x 64 launch:

```
┌─ SM Utilization Histogram ─────────────────────────────────────────┐
│                                                                    │
│  SM  0: ████████████████████████████████████████      64 threads    │
│  SM  1: ████████████████████████████████████████      64 threads    │
│  SM  2: ████████████████████████████████████████      64 threads    │
│  SM  3: ████████████████████████████████████████      64 threads    │
│                                                                    │
│  Total threads: 256        Active SMs: 4                            │
└────────────────────────────────────────────────────────────────────┘
```

Only the first 16 non-empty entries are printed; the totals and the load
balance score cover every slot.

### Warp Distribution per SM

Which warps are active in each workgroup (up to 20 rows printed). With 64
threads per block there is exactly one full warp per workgroup:

```
┌─ Warp Distribution per SM ─────────────────────────────────────────┐
│  SM   │ Warp ID │ Thread Count                                     │
├───────┼─────────┼──────────────────────────────────────────────────┤
│    0  │     0   │       64                                         │
│    1  │     0   │       64                                         │
│    2  │     0   │       64                                         │
│    3  │     0   │       64                                         │
└───────┴─────────┴──────────────────────────────────────────────────┘
```

### Thread-to-Hardware Mapping Samples

The first 10 slots:

```
┌─ Thread-to-Hardware Mapping Samples ───────────────────────────────┐
│  Block(x,y,z)  │ Thread(x,y,z) │  SM  │ Warp │ Lane │              │
├────────────────┼───────────────┼──────┼──────┼──────┼──────────────┤
│  (  0, 0, 0)   │  (  0, 0, 0)  │    0 │    0 │    0 │              │
│  (  0, 0, 0)   │  ( 63, 0, 0)  │    0 │    0 │   63 │              │
│  (  1, 0, 0)   │  (  0, 0, 0)  │    1 │    0 │    0 │              │
└────────────────┴───────────────┴──────┴──────┴──────┴──────────────┘
```

### Load Balance Score

A percentage indicating how evenly the slots are spread across the observed
workgroup ids (100% = every workgroup has the same number of threads).

## Implementation Details

The eBPF probe (`maca_threadscheduling_dynamic_hook.bpf.c`) runs at kernel
entry on every GPU thread and:

1. Looks up its private slot in the per-thread array map.
2. Reads workgroup/warp/lane via helpers 509-511.
3. Records the block and thread indices and a `clock64()` timestamp.

The loader (`maca_threadscheduling_dynamic_hook.c`) periodically:

1. Copies the whole slot array with one map lookup.
2. Skips slots whose timestamp is zero (thread never ran).
3. Builds the SM and warp histograms, samples and the load balance score.

## Notes and limitations

- `sm_id` is `blockIdx.x`, not a physical SM id; do not compare it with
  `mcDeviceProp` values.
- `timestamp` is `clock64()`, which is per-CU and can rewind, so it is recorded
  but not used in the report.
- The slot array is sized by `GPROBE_MAP_GPU_THREAD_COUNT` at map creation
  time. A larger launch silently drops the extra threads (and warns in the
  agent log); a much larger value wastes memory.
- Only one kernel is traced. Change the `SEC("kprobe/...")` mangled name to
  trace another kernel.
- Attaching requires the kernel source (`GPROBE_MACA_SOURCE`) because the MACA
  backend instruments at the LLVM IR level. For late attach the variable must
  be present in the target's environment when it starts.
