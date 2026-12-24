# MACA Host Map Test - host-backed GPU map types

MetaX MACA port of `example/gpu/host_map_test`.

## Overview

The CUDA example tests two map types whose values are stored in **host (CPU)
memory** instead of GPU device memory:

| CUDA map type | ID | Meaning |
|---------------|----|---------|
| `BPF_MAP_TYPE_PERGPUTD_ARRAY_HOST_MAP` | 1512 | per-GPU-thread storage in host memory |
| `BPF_MAP_TYPE_GPU_ARRAY_HOST_MAP` | 1513 | shared storage in host memory |

On MACA these two types do not exist, because the whole family of MACA array
maps is **already host-backed**:

| MACA map type | ID | CUDA equivalent used here |
|---------------|----|---------------------------|
| `BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP` | 1502 | 1512 (`PERGPUTD_ARRAY_HOST_MAP`) |
| `BPF_MAP_TYPE_GPU_ARRAY_MAP` | 1503 | 1513 (`GPU_ARRAY_HOST_MAP`) |

## Why MACA has no separate HOST map types

CUDA's HOST maps were added for Tegra, where GPU IPC is unavailable: values
live in pinned host memory and the GPU reaches them through the host<->device
pointer mapping.

MACA has the same restriction - `mcIpcOpenMemHandle` only works for `fork` +
`exec` descendants, which the gprobe server/agent model (two independently
spawned processes) does not satisfy. So the MACA array maps keep their storage
in the gprobe shm segment:

```
                     gprobe shm segment (registered host memory)
   ┌───────────────────────────────────────────────────────────────┐
   │  maps: 1502 per-thread slots / 1503 shared slots               │
   └───────────────────────────────────────────────────────────────┘
        ▲                                    ▲
        │ host reads/writes directly         │ GPU reads/writes through
        │ (syscall-server, loader)           │ mcHostGetDevicePointer
        │                                    │ (trampoline extra_buffer)
```

`register_maca_host_memory()` registers the whole segment,
`maca_gpu_per_thread_array_map_impl` / `maca_gpu_shared_array_map_impl` return
its device mapping as `extra_buffer`, and the trampoline uses it as the array
base. GPU writes therefore land directly in the memory the host loader reads -
the exact behaviour the CUDA host-map example verifies.

## What the probes do

`vec_add.maca` launches `vectorAdd<<<1, 10>>>` once per second, so every launch
runs 10 GPU threads.

**kprobe (`maca__probe`)**, per thread:

- stores the entry timestamp in `thread_timestamp` (1502, key 0);
- increments `shared_counter[threadIdx.x % 10]` (1503) with a
  lookup + update pair (non-atomic, last writer wins);
- thread 0 prints one `maca_host_map_test: kernel entry recorded` line.

**kretprobe (`maca__retprobe`)**, per thread:

- reads its own entry timestamp back and computes the duration;
- increments `perthread_counter[0]` (1502, private slot, no contention);
- stores the duration in `perthread_counter[1]`;
- stores `threadIdx.x` in `perthread_counter[2]` for verification;
- thread 0 prints one `maca_host_map_test: kernel exit recorded` line.

The log messages carry no per-thread arguments on purpose, see the caveats.

## Building

```bash
# From the gprobe root directory
make -C example/gpu/maca_host_map_test
```

Requirements:

- gprobe built with MACA support (`-DGPROBE_ENABLE_MACA_ATTACH=1`)
- MACA toolkit at `/opt/maca` (override with `MACA_PATH=...`)

## Running

Two terminals, the server first:

```bash
# Terminal 1: syscall-server + loader
./example/gpu/maca_host_map_test/run_server.sh 30

# Terminal 2: agent + vec_add
./example/gpu/maca_host_map_test/run_agent.sh 25
```

Both scripts export `GPROBE_MAP_GPU_THREAD_COUNT=16`; the value sizes the 1502
maps and must be at least the number of GPU threads (10). Keep it identical on
both sides - the syscall-server allocates the per-thread buffer.

Between two runs, remove `/dev/shm/gprobe_maps_shm` to start from a clean shm
segment.

## Expected output

Loader (server side), once per second (measured on a MACA host, after 15
launches):

```
16:05:30
  [shared_counter map (1503 GPU_ARRAY_MAP, host-backed)]
    key=0  value: 15
    key=1  value: 15
    ...
    key=9  value: 15
    total=150 (shared slots; one writer per slot with 10 threads)
  [perthread_counter map (1502 PERGPUTD_ARRAY_MAP, host-backed)]
    key=0  (call_count): total=150 (from 10 threads)
    key=1  (exec_cycles): total=112283120 (from 10 threads)
    key=2  (thread_id): total=45 (from 9 threads)
  [thread_timestamp map (1502 PERGPUTD_ARRAY_MAP, host-backed)]
    key=0: 10 threads have timestamps
```

Agent side, per launch:

```
[Iteration 15] Kernel completed with 10 threads
  C[0] = 0 (expected 0)
  C[1] = 3 (expected 3)
maca_host_map_test: kernel entry recorded
maca_host_map_test: kernel exit recorded
```

What to check:

- `call_count` grows by exactly 10 per launch (one per GPU thread, no lost
  updates - each thread owns its slot);
- `thread_id` total is `0+1+...+9 = 45` and only 9 slots are non-zero, because
  thread 0 stores the value 0 (which the loader counts as empty). This proves
  the per-thread slots are written by the *matching* GPU thread;
- `exec_cycles` total is 10x the per-thread duration;
- with 10 threads and 10 keys each thread owns one `shared_counter` slot, so
  every slot equals the number of launches. Lower `HOST_MAP_MAX_ENTRIES` (or
  launch more threads than keys) to see the non-atomic read-modify-write lose
  updates;
- all of it is read by the host without any device-to-host copy.

## Notes and caveats

- **Duration unit is clock cycles, not nanoseconds.** Helper 502 is
  `clock64()` on MACA (per-CU cycles), so `exec_cycles` is only useful as a
  relative measure. The counter resolution is coarse enough that all threads of
  one launch can report the same start stamp and the same duration.
- **`bpf_printk` arguments are not per-thread on MACA.** The trampoline fills
  one shared IPC request buffer before calling the serialized lane loop, so
  every lane ends up printing the values of the last active lane. The example
  therefore prints a fixed message from thread 0 only; all per-thread numbers
  are read from the maps, which are correct because the 1502/1503 fast path
  writes straight to the per-thread slot.
- **`shared_counter` is not atomic.** `*value + 1` is a read-modify-write
  overwrite. With 10 threads over 10 keys each thread owns one key, so nothing
  is lost; reduce `HOST_MAP_MAX_ENTRIES` to create contention.
- **Per-thread slot count** comes from `GPROBE_MAP_GPU_THREAD_COUNT` on the
  syscall-server side. If it is smaller than `gridDim.x * blockDim.x`, the
  trampoline warns and the extra threads write past the buffer.
- The loader relies on `bpf_map_get_next_key()`; `maca_gpu_shared_array_map_impl`
  needs the NULL-key ("first key") case, which this example exercised.

## Troubleshooting

**Loader exits with `bpf_map_lookup_elem failed`**

- Start `run_server.sh` before `run_agent.sh`;
- remove a stale `/dev/shm/gprobe_maps_shm` from a previous run.

**All slots stay zero**

- `GPROBE_MAP_GPU_THREAD_COUNT` must match on both sides (16 by default);
- check that the agent actually attached (`SPDLOG_LEVEL=info` shows the MACA
  attach and instrumentation logs);
- the kernel symbol must stay `_Z9vectorAddPKfS0_Pf`; renaming `vectorAdd` or
  changing its signature breaks the `SEC()` names.

**`mcHostUnregister() failed: driver shutting down` at exit**

- Harmless MACA teardown warning, it does not affect the results.

## Related examples

- `example/gpu/host_map_test` - the CUDA original (1512 / 1513)
- `example/gpu/maca_threadhist` - per-GPU-thread histogram (1502 only)
- `example/gpu/maca_gpu_shared_map` - shared 1503 + hash 1501
- `example/gpu/maca_kernelretsnoop` - GPU ringbuf events (1527)
