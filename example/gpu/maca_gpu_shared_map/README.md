# MACA Shared GPU Maps (`maca_gpu_shared_map`)

Port of `example/gpu/gpu_shared_map/` (CUDA) to the MetaX MACA platform. It
shows the two **single-copy** (non-per-thread) GPU map types: the device writes
from a kprobe/kretprobe and the host (syscall-server) only reads.

## What it demonstrates

| Map | Type | Write path from the GPU |
|---|---|---|
| `counter` | `BPF_MAP_TYPE_GPU_ARRAY_MAP` (1503) | trampoline fast path, `memcpy` overwrite into the shared segment |
| `counter_per_thread` | `BPF_MAP_TYPE_GPU_HASH_MAP` (1501) | helper IPC request (`MAP_UPDATE`) served by the agent, then the host-side hash map |

- `kretprobe/_Z9vectorAddPKfS0_Pf` (`maca__retprobe`): `counter[0] += 1` as a
  read-modify-overwrite, and every thread also prints once per launch via
  helper 6 when its combined id is 0; that same thread updates the hash map
  with `pid -> counter value`.
- `kprobe/_Z9vectorAddPKfS0_Pf` (`maca__probe`): looks up `counter[0]` (unused
  value, kept for parity with the CUDA original) and prints
  `gpu_update_kprobe` once.
- Both maps are shared, so map size does **not** depend on the launch size and
  `GPROBE_MAP_GPU_THREAD_COUNT` is irrelevant here.
- MACA has no device-side buffer for `1501`: the runtime backs it with the
  shm-based `lru_var_hash_map_impl` in
  `runtime/src/handler/map_handler.cpp` (lookup/update/delete/get_next_key/
  init/free), so the GPU only reaches it through helper 1/2 IPC requests.

## Build

Requirements: MACA SDK at `/opt/maca` (`mxcc`), clang with BPF target, `libelf`.

```sh
make -C example/gpu/maca_gpu_shared_map
```

gprobe must be configured with `-DGPROBE_ENABLE_MACA_ATTACH=ON
-DBUILD_LLVM_MACA_CLI=ON -DGPROBE_MACA_ROOT=/opt/maca`.

## Run

```sh
# terminal 1 — syscall-server + loader (reads the maps)
bash example/gpu/maca_gpu_shared_map/run_server.sh 30

# terminal 2 — agent injected into vec_add (writes the maps)
bash example/gpu/maca_gpu_shared_map/run_agent.sh 25
```

## Expected output

Agent/target side:

```
Launch Vector Addition with Pid 12345
C[0] = 0 (expected 0)
C[1] = 3 (expected 3)
```

Server side, once per second (measured on a MACA host: one launch per second,
so both counters grow by one per poll):

```
Monitoring shared GPU maps (agent writes, server reads)
Hit Ctrl-C to end.
counter[0]=2
	pid=12345     calls: 2
counter[0]=3
	pid=12345     calls: 3
```

## Caveats

- **Non-atomic updates.** `read, add, write` is an overwrite, not an atomic
  add. Ten threads update `counter[0]` in the same launch, so the value grows
  by at most 10 per launch and loses some updates. In practice the ten threads
  of one launch read the same value and the counter grows by one per launch.
  Verify the trend, not an exact count. `counter_per_thread` has the same
  semantics.
- **Timing of the hash map.** The 1501 update goes through the helper IPC
  request, which the agent serves asynchronously; `calls:` can lag the array
  counter by one poll interval.
- **Pid.** The key is `bpf_get_current_pid_tgid() >> 32`, resolved on the host
  side, so it is the pid of the injected process (the `Pid` printed by
  `vec_add`), not a device-side thread id.
- Only threads 0..9 actually compute `C` (`1 block x 10 threads`, 1M-element
  buffer), same as the CUDA original; the rest of `C` stays zero.

## Files

- `maca_gpu_shared_map.bpf.c` — the two probes and both map updates.
- `maca_gpu_shared_map.c` — server loader: reads `counter[0]` and iterates the
  hash map each second.
- `vec_add.maca` — the target program: `1 x 10` threads, once per second.
- `run_server.sh` / `run_agent.sh` — the two terminals of the end-to-end run.
