// SPDX-License-Identifier: (LGPL-2.1 OR BSD-2-Clause)
/*
 * MACA port of example/gpu/gpu_shared_map.
 *
 * Observes the shared (non-per-thread) GPU maps: counter[0] is written by the
 * device in the kretprobe, counter_per_thread is a 1501 hash map updated from
 * the device through the helper IPC path. The server only reads; all writes
 * happen on the agent side.
 */
#define _GNU_SOURCE
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "./.output/maca_gpu_shared_map.skel.h"

#define warn(...) fprintf(stderr, __VA_ARGS__)

static volatile int exiting;

static void sig_handler(int sig)
{
	exiting = 1;
}

static int libbpf_print_fn(enum libbpf_print_level level, const char *format,
			   va_list args)
{
	return vfprintf(stderr, format, args);
}

int main()
{
	struct maca_gpu_shared_map_bpf *skel;
	int err = 0;

	libbpf_set_print(libbpf_print_fn);
	libbpf_set_strict_mode(LIBBPF_STRICT_ALL);
	// Force flushing so the expected strings show up immediately even when
	// stdout is redirected to a file.
	setvbuf(stdout, NULL, _IONBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);
	signal(SIGINT, sig_handler);
	signal(SIGTERM, sig_handler);

	skel = maca_gpu_shared_map_bpf__open();
	if (!skel) {
		fprintf(stderr, "open skel failed\n");
		return 1;
	}
	err = maca_gpu_shared_map_bpf__load(skel);
	if (err) {
		fprintf(stderr, "load skel failed: %d\n", err);
		goto cleanup;
	}
	err = maca_gpu_shared_map_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "attach skel failed: %d\n", err);
		goto cleanup;
	}

	printf("Monitoring shared GPU maps (agent writes, server reads)\n");
	printf("Hit Ctrl-C to end.\n");

	// Observe-only: no server-side writeback; rely on agent/device-side
	// updates
	while (!exiting) {
		uint32_t key = 0;
		uint64_t value = 0;
		int mapfd = bpf_map__fd(skel->maps.counter);
		if (bpf_map_lookup_elem(mapfd, &key, &value) == 0) {
			printf("counter[0]=%lu\n", (unsigned long)value);
		}
		uint32_t *prev_key = NULL;
		key = 0;
		err = 0;
		int fd = bpf_map__fd(skel->maps.counter_per_thread);
		while (1) {
			err = bpf_map_get_next_key(fd, prev_key, &key);
			if (err) {
				if (errno == ENOENT) {
					err = 0;
					break;
				}
				warn("bpf_map_get_next_key failed: %s\n",
				     strerror(errno));
				return err;
			}
			err = bpf_map_lookup_elem(fd, &key, &value);
			if (err) {
				warn("bpf_map_lookup_elem failed: %s\n",
				     strerror(errno));
				return err;
			}
			printf("	pid=%d     calls: %ld\n", key, value);
			prev_key = &key;
		}
		sleep(1);
	}

cleanup:
	maca_gpu_shared_map_bpf__destroy(skel);
	return err != 0;
}
