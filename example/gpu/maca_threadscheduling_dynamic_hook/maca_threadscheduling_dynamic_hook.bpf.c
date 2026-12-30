// SPDX-License-Identifier: MIT
/*
 * MACA SM/warp/lane mapping probe, dynamic-hook-friendly variant: port of
 * example/gpu/threadscheduling_dynamic_hook/threadscheduling.bpf.c.
 *
 * Same probe body as example/gpu/maca_threadscheduling: every GPU thread
 * gets a private slot in a BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP (1502) and the
 * loader aggregates the slots into the SM/warp histograms on the host. No
 * device-side hash maps and no atomics, which would have to survive the
 * eBPF -> LLVM IR -> mxcc path.
 *
 * The only difference is the kprobe target: vec_add.maca here passes N as
 * a kernel argument, so the mangled name gains a trailing 'i'
 * (_Z9vectorAddPKfS0_Pfi). Passing N per launch keeps the instrumented
 * kernel correct after late attach, when the freshly loaded module's
 * __constant__ globals would otherwise be unpopulated.
 */
#define BPF_NO_GLOBAL_DATA
#include <vmlinux.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

#define BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP 1502

/*
 * Layout must match struct gpu_thread_info in
 * maca_threadscheduling_dynamic_hook.c.
 */
struct gpu_thread_info {
	/* Hardware scheduling information */
	u64 sm_id;
	u64 warp_id;
	u64 lane_id;

	/* Logical block/thread indices */
	u64 block_x;
	u64 block_y;
	u64 block_z;
	u64 thread_x;
	u64 thread_y;
	u64 thread_z;

	/* Helper 502: clock64() cycles on MACA, per-CU, not a wall clock */
	u64 timestamp;
};

/*
 * One slot per global GPU thread, indexed by getGlobalThreadId() in the
 * trampoline. max_entries is 1: the per-thread dimension is sized from
 * GPROBE_MAP_GPU_THREAD_COUNT on the syscall-server side, and the value
 * size is sizeof(struct gpu_thread_info).
 */
struct {
	__uint(type, BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP);
	__uint(max_entries, 1);
	__type(key, u32);
	__type(value, struct gpu_thread_info);
} per_thread SEC(".maps");

/* GPU helpers, implemented by attach/maca_attach_impl/trampoline. */
static const u64 (*bpf_get_globaltimer)(void) = (void *)502;
static const u64 (*bpf_get_block_idx)(u64 *x, u64 *y, u64 *z) = (void *)503;
static const u64 (*bpf_get_thread_idx)(u64 *x, u64 *y, u64 *z) = (void *)505;
static const u64 (*bpf_get_sm_id)(void) = (void *)509;
static const u64 (*bpf_get_warp_id)(void) = (void *)510;
static const u64 (*bpf_get_lane_id)(void) = (void *)511;

/*
 * Runs at kernel entry on every GPU thread. The maca__ prefix routes the
 * program to maca_attach_impl; the target is the mxcc-mangled vectorAdd
 * name with the trailing int N parameter.
 */
SEC("kprobe/_Z9vectorAddPKfS0_Pfi")
int maca__probe_threadscheduling_dynamic_hook(void)
{
	u64 bx = 0, by = 0, bz = 0;
	u64 tx = 0, ty = 0, tz = 0;
	u32 key = 0;
	struct gpu_thread_info *info;

	info = bpf_map_lookup_elem(&per_thread, &key);
	if (!info)
		return 0;

	/*
	 * 509/510/511. On MACA these are approximations, not the physical
	 * %smid/%warpid/%laneid: sm_id is blockIdx.x (the workgroup id) and
	 * warp/lane are derived from threadIdx.x and the 64-wide wavefront.
	 */
	info->sm_id = bpf_get_sm_id();
	info->warp_id = bpf_get_warp_id();
	info->lane_id = bpf_get_lane_id();

	bpf_get_block_idx(&bx, &by, &bz);
	bpf_get_thread_idx(&tx, &ty, &tz);

	info->block_x = bx;
	info->block_y = by;
	info->block_z = bz;
	info->thread_x = tx;
	info->thread_y = ty;
	info->thread_z = tz;
	info->timestamp = bpf_get_globaltimer();

	return 0;
}

char LICENSE[] SEC("license") = "GPL";
