// MACA (MetaX) GPU ringbuf map: host-backed per-thread rings in the shm
// segment, drained by the syscall-server. See the header for the design.
#include "maca_gpu_ringbuf_map.hpp"
#include "gprobe_shm.hpp"
#include "gprobe_shm_internal.hpp"
#include "maca_env_guard.hpp"
#include "linux/bpf.h"
#include "spdlog/spdlog.h"
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>

using namespace gprobe;

extern "C" __attribute__((weak)) void
gprobe_set_maca_initializing(bool v) noexcept
{
	(void)v;
}

maca_gpu_ringbuf_map_impl::maca_gpu_ringbuf_map_impl(
	boost::interprocess::managed_shared_memory &memory, uint64_t value_size,
	uint64_t max_entries, uint64_t thread_count)
	: data_buffer(memory.get_segment_manager()), value_size(value_size),
	  max_entries(max_entries), thread_count(thread_count)
{
	entry_size = (value_size + sizeof(uint64_t)) * max_entries +
		     sizeof(maca_ringbuf_header);
	data_buffer.resize(entry_size * thread_count);
	SPDLOG_INFO(
		"Initializing MACA GPU ringbuf map (host-backed), value_size={}, max_entries={}, thread_count={}, total={}",
		value_size, max_entries, thread_count,
		entry_size * thread_count);
}

int maca_gpu_ringbuf_map_impl::drain_data(
	const std::function<void(const void *, uint64_t)> &fn)
{
	// Memory barrier: ensure we see latest GPU writes before reading the
	// header, matching the CUDA drain path.
	std::atomic_thread_fence(std::memory_order_acquire);
	for (uint64_t i = 0; i < thread_count; i++) {
		auto header = (maca_ringbuf_header *)(uintptr_t)(
			data_buffer.data() + i * entry_size);
		if (header->dirty) {
			SPDLOG_WARN("Ignored dirty pages");
			return 0;
		}
		if (header->head != header->tail) {
			// Got data!
			auto real_head = header->head % max_entries;
			__atomic_fetch_add(&header->head, 1, __ATOMIC_SEQ_CST);
			auto buffer_start =
				((char *)header) + sizeof(maca_ringbuf_header) +
				real_head * (value_size + sizeof(uint64_t));
			fn(buffer_start + sizeof(uint64_t),
			   *(uint64_t *)(uintptr_t)buffer_start);
		}
	}

	return 0;
}

void *maca_gpu_ringbuf_map_impl::elem_lookup(const void *key)
{
	(void)key;
	SPDLOG_ERROR("Element lookup is not supported by gpu ringbuf map");
	errno = ENOTSUP;
	return nullptr;
}

long maca_gpu_ringbuf_map_impl::elem_update(const void *key, const void *value,
					    uint64_t flags)
{
	(void)key;
	(void)value;
	(void)flags;
	SPDLOG_ERROR("Element update is not supported by gpu ringbuf map");
	errno = ENOTSUP;
	return -1;
}

long maca_gpu_ringbuf_map_impl::elem_delete(const void *key)
{
	(void)key;
	SPDLOG_ERROR("Element delete is not supported by gpu ringbuf map");
	errno = ENOTSUP;
	return -1;
}

int maca_gpu_ringbuf_map_impl::map_get_next_key(const void *key,
						void *next_key)
{
	(void)key;
	(void)next_key;
	SPDLOG_ERROR("Get next key is not supported by gpu ringbuf map");
	errno = ENOTSUP;
	return -1;
}

void *maca_gpu_ringbuf_map_impl::get_gpu_mem_buffer()
{
	maca::maca_runtime_env_guard env_guard;
	void *dev_ptr = nullptr;
	auto err = mcHostGetDevicePointer(&dev_ptr, data_buffer.data(), 0);
	if (err != mcSuccess) {
		SPDLOG_ERROR(
			"Unable to get device pointer for MACA ringbuf map storage: error code {}",
			(int)err);
		return nullptr;
	}
	return dev_ptr;
}

maca_gpu_ringbuf_map_impl::~maca_gpu_ringbuf_map_impl()
{
	// Nothing to release: the storage lives in the shm segment and the
	// whole-segment registration is owned by ~gprobe_shm.
}
