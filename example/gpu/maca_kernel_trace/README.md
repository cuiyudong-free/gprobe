# MACA Kernel Entry Tracer (`maca_kernel_trace`)

Port of `example/gpu/kernel_trace/` (CUDA) to the MetaX MACA platform. It
attaches a kprobe to the entry of `vectorAdd`, samples the `(0,0)` thread of
every launch, and pushes one event containing the block/thread indices and a
device timestamp into a GPU ring buffer that the host drains from the
syscall-server.

## What it measures

| Field | Source |
|---|---|
| `block_x/y/z` | helper 503 (`blockIdx`) |
| `thread_x/y/z` | helper 505 (`threadIdx`) |
| `globaltimer` | helper 502 (`clock64()`, per-CU cycle counter) |

Only block `(0,0,0)` / thread `(0,0,0)` records, so every kernel launch
contributes exactly one event — the same sampling rule as the CUDA example.

## Runtime support added for this port

The device-side trampoline already implemented
`BPF_MAP_TYPE_GPU_RINGBUF_MAP` (`1527`) writes, but the MACA host side only
knew `1503`/`1502` maps. This branch fills the gap:

- `runtime/src/bpf_map/gpu/maca_gpu_ringbuf_map.{hpp,cpp}` — per-thread rings
  living in the boost shm segment. The GPU writes through the device mapping
  of the registered shm segment (`mcHostGetDevicePointer`, whole segment
  registered by `register_maca_host_memory`), and the syscall-server drains
  the same storage directly, so the poll path makes no MACA runtime call.
- `map_handler` MACA branch: map creation (with the same `bad_alloc` thread
  count clamping as CUDA), element ops (unsupported, like CUDA), `map_free`,
  `max_thread_count`, and the device `extra_buffer` pointer.
- `gprobe_poll_gpu_ringbuf_map` / `gprobe_syscall_server__poll_gpu_ringbuf_map`
  are now compiled for MACA as well, dispatching to the MACA ring impl.

The wire format is identical to CUDA:

```
per thread: | ringbuf_header (24B) | (u64 size + value) x max_entries |
```

## Files

- `vec_add.maca` — GPU program, launches `vectorAdd` as `32 x 128` threads
  (4096 threads) once per second, with the same signature as the CUDA version.
- `maca_kernel_trace.bpf.c` — the `maca__`-prefixed kprobe writing events with
  `bpf_perf_event_output` into the `1527` map.
- `maca_kernel_trace.c` — server loader: attaches the skeleton and polls the
  ring buffer once per second.
- `run_server.sh` / `run_agent.sh` — the two terminals of the end-to-end run.

## Build

Requirements: MACA SDK at `/opt/maca` (`mxcc`), clang with BPF target, `libelf`.

```sh
make -C example/gpu/maca_kernel_trace
```

gprobe itself must be configured with `-DGPROBE_ENABLE_MACA_ATTACH=ON
-DBUILD_LLVM_MACA_CLI=ON -DGPROBE_MACA_ROOT=/opt/maca`. The kprobe is applied
by the LLVM IR instrumentation, so the agent also needs
`GPROBE_MACA_SOURCE` pointing at the source of the instrumented program.

## Run

```sh
# terminal 1 — syscall-server + loader
bash example/gpu/maca_kernel_trace/run_server.sh 30

# terminal 2 — agent injected into vec_add
bash example/gpu/maca_kernel_trace/run_agent.sh 25
```

Both scripts export `GPROBE_MAP_GPU_THREAD_COUNT=4096` unless it is already
set. The value must be at least `gridDim.x * blockDim.x`, otherwise the
trampoline refuses the write with

```
WARNING: getGlobalThreadId(...) exceeds max_thread_count (...) of map ...
```

and the event is dropped. Each thread owns
`(value_size + 8) * max_entries + 24` bytes (`1048` here), so a larger thread
count costs shm proportionally; if the 64MB segment cannot hold it, map
creation halves the count and logs a `Clamped GPU ringbuf thread count` warning.

## Expected output

```
Monitoring vectorAdd kernel entries (GPU ringbuf map)
Hit Ctrl-C to end.
[kernel_trace] ts=1844674... block=(0,0,0) thread=(0,0,0)
[kernel_trace] total events: 1
[kernel_trace] ts=1844675... block=(0,0,0) thread=(0,0,0)
[kernel_trace] total events: 2
```

Meanwhile `vec_add` prints `vectorAdd => C[0]=0.0 C[1]=4.0` every second.

## Notes and limitations

- `globaltimer` is `clock64()`: cycles on the current CU, not a nanosecond
  wall clock, and it can rewind between CUs. Use it as a monotonic-per-launch
  stamp (or convert with `MACA_CLOCK_HZ`), not as an absolute time.
- One event per launch: only the origin thread writes. Tracing every thread
  would require one ring per thread and a much larger shm allocation.
- The ring is drained one event per thread per poll call; with one producer
  thread and `max_entries=16` this keeps up with a 1 Hz launch rate.
- Only one kernel is traced. Change the `SEC("kprobe/...")` mangled name to
  trace another kernel.
- The map storage lives in `/dev/shm`; clean up leftover segments between runs
  exactly like the other MACA examples.
