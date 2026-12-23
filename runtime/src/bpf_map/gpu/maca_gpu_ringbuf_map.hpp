#ifndef _MACA_GPU_RINGBUF_MAP_HPP
#define _MACA_GPU_RINGBUF_MAP_HPP

#include "bpf_map/map_common_def.hpp"
#include <mc_runtime.h>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace gprobe
{

// Layout of the per-thread ring buffer header written by the MACA
// trampoline (attach/maca_attach_impl/trampoline/default_trampoline.maca)
// and by nv_gpu_ringbuf_map_impl on CUDA. Keep the fields and their order
// in sync with the device side: the trampoline addresses
// value_size/max_entries/thread_count through MapBasicInfo, and only the
// per-thread slot base is computed on the host.
struct maca_ringbuf_header {
	uint64_t head;
	uint64_t tail;
	int dirty;
};

// MACA (MetaX) GPU ringbuf map. Same wire format as the CUDA port, but the
// per-thread storage lives in the boost shm segment instead of a CUDA host
// allocation:
//   - the GPU side writes through the device mapping of the registered shm
//     segment (register_maca_host_memory), obtained via
//     get_gpu_mem_buffer();
//   - the syscall-server drains the same storage directly through the shm
//     (drain_data), so no MACA runtime call happens in the poll path.
class maca_gpu_ringbuf_map_impl {
	bytes_vec data_buffer;
	uint64_t value_size;
	uint64_t max_entries;
	uint64_t thread_count;
	uint64_t entry_size;

    public:
	const static bool should_lock = true;

	maca_gpu_ringbuf_map_impl(
		boost::interprocess::managed_shared_memory &memory,
		uint64_t value_size, uint64_t max_entries,
		uint64_t thread_count);

	void *elem_lookup(const void *key);

	long elem_update(const void *key, const void *value, uint64_t flags);

	long elem_delete(const void *key);

	int map_get_next_key(const void *key, void *next_key);

	// Only to be called at syscall server side
	int
	drain_data(const std::function<void(const void *, uint64_t size)> &fn);

	// Device-visible address of the ring storage (agent side; the whole
	// shm segment is registered by register_maca_host_memory, so the
	// returned device pointer aliases the same memory the host sees).
	void *get_gpu_mem_buffer();
	uint64_t get_max_thread_count() const
	{
		return thread_count;
	}
	virtual ~maca_gpu_ringbuf_map_impl();
};

} // namespace gprobe

#endif
