// SPDX-License-Identifier: MIT
/*
 * MACA port of example/gpu/host_map_test/host_map_test.bpf.c.
 *
 * CUDA's HOST map types exist because Tegra has no GPU IPC: the values live
 * in host (pinned) memory and the GPU reaches them through the host<->device
 * pointer mapping.
 *
 *   BPF_MAP_TYPE_PERGPUTD_ARRAY_HOST_MAP (1512) - per-GPU-thread host storage
 *   BPF_MAP_TYPE_GPU_ARRAY_HOST_MAP       (1513) - shared host storage
 *
 * MACA has the same IPC restriction (mcIpcOpenMemHandle only works for
 * fork+exec descendants, which the server/agent model does not have), so
 * gprobe's MACA array maps are already host-backed by design:
 *
 *   BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP (1502) == CUDA 1512
 *   BPF_MAP_TYPE_GPU_ARRAY_MAP       (1503) == CUDA 1513
 *
 * The value storage lives in the gprobe shm segment (see
 * maca_gpu_per_thread_array_map.hpp / maca_gpu_shared_array_map.hpp),
 * register_maca_host_memory() registers the whole segment and the trampoline
 * hands the GPU the mapped host pointer as extra_buffer. GPU writes therefore
 * land directly in the memory the host loader reads - which is exactly the
 * behaviour this example checks.
 *
 * Differences from the CUDA version:
 *   - the program names carry the `maca__` prefix so maca_attach_impl routes
 *     them to the MACA backend;
 *   - helper 502 is clock64() cycles per CU, not a nanosecond wall clock, so
 *     the duration is reported as `exec_cycles`.
 */
#define BPF_NO_GLOBAL_DATA
#include <vmlinux.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

// Map type IDs (from gprobe_shm.hpp)
#define BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP 1502 // per-GPU-thread, host-backed
#define BPF_MAP_TYPE_GPU_ARRAY_MAP 1503	    // shared, host-backed

// Number of entries of the host maps (must match maca_host_map_test.c)
#define HOST_MAP_MAX_ENTRIES 10

// GPU helper functions
static const void (*ebpf_puts)(const char *) = (void *)501;
static const u64 (*bpf_get_globaltimer)(void) = (void *)502;
static const u64 (*bpf_get_thread_idx)(u64 *x, u64 *y, u64 *z) = (void *)505;

/*
 * Per-GPU-Thread Array Map (host-backed)
 *
 * Each GPU thread has its own independent storage. A host lookup returns the
 * whole per-thread block: thread_count * sizeof(u64) bytes.
 *   key 0: call count of the thread
 *   key 1: last execution duration (clock64 cycles)
 *   key 2: threadIdx.x (for verification)
 */
struct {
	__uint(type, BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP);
	__uint(max_entries, HOST_MAP_MAX_ENTRIES);
	__type(key, u32);
	__type(value, u64);
} perthread_counter SEC(".maps");

/*
 * Shared Array Map (host-backed)
 *
 * All GPU threads share the same storage (single copy, last writer wins).
 * Each thread increments the slot selected by threadIdx.x % HOST_MAP_MAX_ENTRIES.
 */
struct {
	__uint(type, BPF_MAP_TYPE_GPU_ARRAY_MAP);
	__uint(max_entries, HOST_MAP_MAX_ENTRIES);
	__type(key, u32);
	__type(value, u64);
} shared_counter SEC(".maps");

/*
 * Per-thread entry timestamp (host-backed)
 */
struct {
	__uint(type, BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP);
	__uint(max_entries, 1);
	__type(key, u32);
	__type(value, u64);
} thread_timestamp SEC(".maps");

/*
 * Kernel entry probe
 *
 * - Record the entry timestamp of this thread
 * - Increment the shared counter (demonstrates contention / last-writer-wins)
 */
SEC("kprobe/_Z9vectorAddPKfS0_Pf")
int maca__probe(void)
{
	u64 tid_x, tid_y, tid_z;
	bpf_get_thread_idx(&tid_x, &tid_y, &tid_z);

	// Store the entry timestamp of this thread (per-thread slot)
	u32 key = 0;
	u64 ts = bpf_get_globaltimer();
	bpf_map_update_elem(&thread_timestamp, &key, &ts, (u64)BPF_ANY);

	// Increment the shared counter
	u32 shared_key = (u32)(tid_x % HOST_MAP_MAX_ENTRIES);
	u64 *shared_val = bpf_map_lookup_elem(&shared_counter, &shared_key);
	if (shared_val) {
		u64 newv = *shared_val + 1;
		bpf_map_update_elem(&shared_counter, &shared_key, &newv,
				    (u64)BPF_ANY);
	} else {
		u64 one = 1;
		bpf_map_update_elem(&shared_counter, &shared_key, &one,
				    (u64)BPF_ANY);
	}

	// Only thread 0 prints. On MACA the helper IPC request buffer is shared
	// per warp, so trace_printk arguments always come from the last active
	// lane; a fixed message keeps the log honest, and the per-thread values
	// are read back from the maps instead.
	if (tid_x == 0)
		bpf_printk("maca_host_map_test: kernel entry recorded\n");
	return 0;
}

/*
 * Kernel exit probe
 *
 * - Compute the per-thread execution duration
 * - Increment the per-thread counter (no contention: private slot)
 * - Store the duration and threadIdx.x in the per-thread map
 */
SEC("kretprobe/_Z9vectorAddPKfS0_Pf")
int maca__retprobe(void)
{
	u64 tid_x, tid_y, tid_z;
	bpf_get_thread_idx(&tid_x, &tid_y, &tid_z);

	// Read back this thread's entry timestamp
	u32 key = 0;
	u64 *start_ts = bpf_map_lookup_elem(&thread_timestamp, &key);
	u64 duration = 0;

	if (start_ts && *start_ts > 0) {
		u64 end_ts = bpf_get_globaltimer();
		duration = end_ts - *start_ts;
	}

	// key 0: call count (private slot, so no atomic needed)
	u32 count_key = 0;
	u64 *cnt = bpf_map_lookup_elem(&perthread_counter, &count_key);
	if (cnt) {
		u64 newv = *cnt + 1;
		bpf_map_update_elem(&perthread_counter, &count_key, &newv,
				    (u64)BPF_ANY);
	} else {
		u64 one = 1;
		bpf_map_update_elem(&perthread_counter, &count_key, &one,
				    (u64)BPF_ANY);
	}

	// key 1: last execution duration in clock64 cycles
	u32 time_key = 1;
	bpf_map_update_elem(&perthread_counter, &time_key, &duration,
			    (u64)BPF_ANY);

	// key 2: threadIdx.x (for verification)
	u32 tid_key = 2;
	bpf_map_update_elem(&perthread_counter, &tid_key, &tid_x, (u64)BPF_ANY);

	// Same reasoning as the entry probe: one line per launch, the per-thread
	// counts/durations live in perthread_counter.
	if (tid_x == 0)
		bpf_printk("maca_host_map_test: kernel exit recorded\n");
	return 0;
}

char LICENSE[] SEC("license") = "GPL";
