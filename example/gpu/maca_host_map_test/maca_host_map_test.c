// SPDX-License-Identifier: (LGPL-2.1 OR BSD-2-Clause)
/*
 * MACA host map test loader: port of example/gpu/host_map_test/host_map_test.c.
 *
 * The CUDA example reads two host-backed map types:
 *   BPF_MAP_TYPE_PERGPUTD_ARRAY_HOST_MAP (1512) -> MACA 1502
 *   BPF_MAP_TYPE_GPU_ARRAY_HOST_MAP       (1513) -> MACA 1503
 * On MACA both are backed by the registered gprobe shm segment (see the .bpf.c
 * header), so the host side reads the values the GPU wrote without any copy.
 *
 * Additions over the CUDA loader:
 *   - the per-thread map size comes from GPROBE_MAP_GPU_THREAD_COUNT (the same
 *     variable the syscall-server uses), then defaults to 16;
 *   - the per-thread maps are printed as a compact "total / active threads"
 *     summary so a large thread count does not flood the terminal.
 */
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <stdint.h>
#include <stdarg.h>
#include <sys/resource.h>
#include <bpf/libbpf.h>
#include <bpf/bpf.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>
#include "maca_host_map_test.skel.h"

#define warn(...) fprintf(stderr, __VA_ARGS__)

// Default GPU thread count for the 1502 maps. Keep this consistent with
// gprobe's runtime default (gprobe_shm.hpp) and vec_add.maca's 1 x 10 launch.
#define GPU_THREAD_COUNT_DEFAULT 16

// Must match the BPF code
#define HOST_MAP_MAX_ENTRIES 10

static uint64_t get_gpu_thread_count(void)
{
	const char *env = getenv("GPROBE_MAP_GPU_THREAD_COUNT");
	char *end = NULL;

	if (env && env[0] != '\0') {
		unsigned long long v;

		errno = 0;
		v = strtoull(env, &end, 10);
		if (errno == 0 && end && *end == '\0' && v > 0)
			return (uint64_t)v;
	}
	return GPU_THREAD_COUNT_DEFAULT;
}

static int libbpf_print_fn(enum libbpf_print_level level, const char *format,
			   va_list args)
{
	return vfprintf(stderr, format, args);
}

static volatile bool exiting = false;

static void sig_handler(int sig)
{
	exiting = true;
}

static int print_stat(struct maca_host_map_test_bpf *obj,
		      uint64_t gpu_thread_count, uint64_t *values,
		      size_t perthread_value_bytes)
{
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	char ts[16];
	uint64_t value;
	int err;

	strftime(ts, sizeof(ts), "%H:%M:%S", tm);
	printf("%-9s\n", ts);

	// shared_counter: BPF_MAP_TYPE_GPU_ARRAY_MAP (1503), single copy
	int shared_fd = bpf_map__fd(obj->maps.shared_counter);
	printf("  [shared_counter map (1503 GPU_ARRAY_MAP, host-backed)]\n");

	uint32_t shared_key, *shared_prev_key = NULL;
	int has_data = 0;
	uint64_t shared_total = 0;
	while (true) {
		err = bpf_map_get_next_key(shared_fd, shared_prev_key,
					   &shared_key);
		if (err) {
			if (errno == ENOENT)
				break;
			warn("bpf_map_get_next_key(shared) failed: %s\n",
			     strerror(errno));
			break;
		}
		err = bpf_map_lookup_elem(shared_fd, &shared_key, &value);
		if (err == 0 && value != 0) {
			printf("    key=%-2" PRIu32 " value: %" PRIu64 "\n",
			       shared_key, value);
			shared_total += value;
			has_data = 1;
		}
		shared_prev_key = &shared_key;
	}
	if (!has_data)
		printf("    (no data yet)\n");
	else
		printf("    total=%" PRIu64
		       " (shared slots; one writer per slot with 10 threads)\n",
		       shared_total);

	// perthread_counter: BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP (1502)
	// A single lookup returns thread_count * value_size bytes.
	int pt_fd = bpf_map__fd(obj->maps.perthread_counter);
	printf("  [perthread_counter map (1502 PERGPUTD_ARRAY_MAP, host-backed)]\n");
	const char *key_names[] = { "call_count", "exec_cycles", "thread_id" };

	uint32_t pt_key, *pt_prev_key = NULL;
	int has_pt_data = 0;
	while (true) {
		err = bpf_map_get_next_key(pt_fd, pt_prev_key, &pt_key);
		if (err) {
			if (errno == ENOENT)
				break;
			warn("bpf_map_get_next_key(perthread) failed: %s\n",
			     strerror(errno));
			break;
		}
		memset(values, 0, perthread_value_bytes);
		err = bpf_map_lookup_elem(pt_fd, &pt_key, values);
		if (err == 0) {
			uint64_t total = 0;
			int active_count = 0;
			uint64_t i;

			for (i = 0; i < gpu_thread_count; i++) {
				if (values[i] != 0) {
					total += values[i];
					active_count++;
				}
			}
			if (total > 0) {
				const char *key_name =
					(pt_key < 3) ? key_names[pt_key] :
						       "unknown";

				printf("    key=%-2" PRIu32 " (%s): total=%"
				       PRIu64 " (from %d threads)\n",
				       pt_key, key_name, total, active_count);
				has_pt_data = 1;
			}
		}
		pt_prev_key = &pt_key;
	}
	if (!has_pt_data)
		printf("    (no data yet)\n");

	// thread_timestamp: also BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP (1502)
	int ts_fd = bpf_map__fd(obj->maps.thread_timestamp);
	printf("  [thread_timestamp map (1502 PERGPUTD_ARRAY_MAP, host-backed)]\n");
	memset(values, 0, perthread_value_bytes);
	uint32_t ts_key = 0;
	err = bpf_map_lookup_elem(ts_fd, &ts_key, values);
	if (err == 0) {
		int active_count = 0;
		uint64_t i;

		for (i = 0; i < gpu_thread_count; i++) {
			if (values[i] != 0)
				active_count++;
		}
		printf("    key=0: %d threads have timestamps\n", active_count);
	}

	fflush(stdout);
	return 0;
}

int main(int argc, char **argv)
{
	struct maca_host_map_test_bpf *skel;
	uint64_t gpu_thread_count = get_gpu_thread_count();
	size_t perthread_value_bytes =
		(size_t)gpu_thread_count * sizeof(uint64_t);
	uint64_t *values;
	int err;

	setvbuf(stdout, NULL, _IONBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);

	printf("MACA Host Map Test - host-backed GPU maps\n");
	printf("=========================================\n");
	printf("\nMap types being tested (CUDA host-map equivalents):\n");
	printf("  - BPF_MAP_TYPE_GPU_ARRAY_MAP (1503) ~= 1513 GPU_ARRAY_HOST_MAP\n");
	printf("      shared storage, all GPU threads write the same slots\n");
	printf("  - BPF_MAP_TYPE_PERGPUTD_ARRAY_MAP (1502) ~= 1512 PERGPUTD_ARRAY_HOST_MAP\n");
	printf("      per-thread storage, one u64 slot per global GPU thread\n");
	printf("  thread slots: %" PRIu64
	       " (GPROBE_MAP_GPU_THREAD_COUNT)\n\n",
	       gpu_thread_count);

	values = calloc(gpu_thread_count, sizeof(*values));
	if (!values) {
		warn("Failed to allocate per-thread buffer (thread_count=%" PRIu64
		     ")\n",
		     gpu_thread_count);
		return 1;
	}

	libbpf_set_print(libbpf_print_fn);
	signal(SIGINT, sig_handler);
	signal(SIGTERM, sig_handler);

	skel = maca_host_map_test_bpf__open();
	if (!skel) {
		fprintf(stderr, "Failed to open BPF skeleton\n");
		free(values);
		return 1;
	}

	err = maca_host_map_test_bpf__load(skel);
	if (err) {
		fprintf(stderr, "Failed to load and verify BPF skeleton\n");
		goto cleanup;
	}

	err = maca_host_map_test_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to attach BPF skeleton\n");
		goto cleanup;
	}

	printf("BPF program loaded and attached. Waiting for MACA kernel events...\n");
	printf("Run vec_add with run_agent.sh in another terminal.\n");
	printf("Hit Ctrl-C to end.\n\n");

	while (!exiting) {
		sleep(1);
		print_stat(skel, gpu_thread_count, values,
			   perthread_value_bytes);
	}

cleanup:
	maca_host_map_test_bpf__destroy(skel);
	free(values);

	return err < 0 ? -err : 0;
}
