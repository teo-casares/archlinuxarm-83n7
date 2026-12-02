/* SPDX-License-Identifier: GPL-2.0 */
#ifndef SURFACE_CAMSV_QUEUE_H
#define SURFACE_CAMSV_QUEUE_H

#include <linux/types.h>

#define SURFACE_CAMSV_QUEUE_BYTES 4096

struct camsv_queue {
	__le32 words[SURFACE_CAMSV_QUEUE_BYTES / 4];
};

/*
 * Build the first single-tag RGB job for CAMSV A in a 4 KiB workspace.
 * Returns descriptor bytes (including the terminator) or a negative errno.
 * Addresses describe disjoint memory regions. Buffer allocation, device
 * ownership and submission are the caller's responsibility.
 */
int surface_camsv_compose_rgb(struct camsv_queue *queue, __u64 queue_dma,
			     __u64 image_dma, __u32 width, __u32 height,
			     __u32 sequence);

#endif
