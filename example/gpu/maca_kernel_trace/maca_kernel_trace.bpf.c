#define BPF_NO_GLOBAL_DATA
#include <vmlinux.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

#define BPF_MAP_TYPE_GPU_RINGBUF_MAP 1527

struct kernel_trace_event {
	u64 block_x, block_y, block_z;
	u64 thread_x, thread_y, thread_z;
	u64 globaltimer;
};

struct {
	__uint(type, BPF_MAP_TYPE_GPU_RINGBUF_MAP);
	// Keep the per-thread rings small: each thread owns
	// (value_size + 8) * max_entries bytes and the storage lives in the
	// 64MB /dev/shm segment shared with the syscall-server.
	__uint(max_entries, 16);
	__type(key, u32);
	__type(value, struct kernel_trace_event);
} events SEC(".maps");

/*
 * Helper ids resolved by the MACA trampoline:
 *   502 -> clock64() (per-CU cycle counter, not a wall clock)
 *   503 -> blockIdx
 *   505 -> threadIdx
 */
static const u64 (*bpf_get_globaltimer)(void) = (void *)502;
static const u64 (*bpf_get_block_idx)(u64 *x, u64 *y, u64 *z) = (void *)503;
static const u64 (*bpf_get_thread_idx)(u64 *x, u64 *y, u64 *z) = (void *)505;

SEC("kprobe/_Z9vectorAddPKfS0_Pfi")
int maca__kernel_trace()
{
	struct kernel_trace_event ev = {};

	bpf_get_block_idx(&ev.block_x, &ev.block_y, &ev.block_z);
	bpf_get_thread_idx(&ev.thread_x, &ev.thread_y, &ev.thread_z);
	// Sample only one thread so each launch contributes exactly one
	// event, like the CUDA example.
	if (ev.block_x != 0 || ev.block_y != 0 || ev.block_z != 0 ||
	    ev.thread_x != 0 || ev.thread_y != 0 || ev.thread_z != 0)
		return 0;
	ev.globaltimer = bpf_get_globaltimer();
	bpf_perf_event_output(NULL, &events, 0, &ev, sizeof(ev));
	return 0;
}

char LICENSE[] SEC("license") = "GPL";
