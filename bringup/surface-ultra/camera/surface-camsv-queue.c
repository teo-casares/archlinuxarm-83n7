// SPDX-License-Identifier: GPL-2.0
/*
 * In-memory first-frame command composer for Surface CAMSV A, tag 0, packed
 * RAW10. No register or DMA submission path. The two modes are compared with
 * Surface CAMSYS 2.22 by replay-camsv.py. Offsets below are relative to CAMSV A.
 */
#include <asm/byteorder.h>
#include <linux/errno.h>
#include "surface-camsv-queue.h"
#ifdef __KERNEL__
#include <linux/string.h>
#else
#include <string.h>
#endif

#define CAMSV_A_DEST 0x500000
#define DMA_LIMIT (1ULL << 40)

struct camsv_reg {
	__u32 offset;
	__u32 value;
};

static int compose_rgb(struct camsv_queue *queue, __u64 queue_dma, __u64 image_dma,
		       __u32 width, __u32 height, __u32 stride, __u32 sequence)
{
	__u32 count, i;

	/* Repeated register destinations belong to distinct configuration stages. */
	const struct camsv_reg writes[] = {
		/* Tag 0 grab window, format, frame-buffer control and DMA packing */
		{ 0x0548, width << 16 }, { 0x054c, height << 16 },
		{ 0x0554, 0 }, { 0x055c, 1 }, { 0x0540, 0x8000 },
		{ 0x1210, (stride << 16) | 0x10 }, { 0x1a10, 0x10 },
		{ 0x0554, 8 }, { 0x1210, (stride << 16) | 0x10 },
		{ 0x1200, (__u32)image_dma }, { 0x1204, (__u32)(image_dma >> 32) },
		{ 0x1218, 0 }, { 0x121c, 0 }, { 0x1220, 0 }, { 0x1224, 0 },
		{ 0x0540, 0x8080 },
		/* Sensor, timestamp and DMA configuration */
		{ 0x0140, 1 }, { 0x018c, 3 }, { 0x0170, 0x20 }, { 0x0144, 0 },
		{ 0x0040, 1 }, { 0x0044, 0 }, { 0x1f30, 0 },
		/* Frame-done, error, start-of-frame and channel interrupts */
		{ 0x0344, 0x000f0000 }, { 0x034c, 0x701 }, { 0x035c, 4 },
		{ 0x036c, 0x11111111 }, { 0x01d4, 0 }, { 0x01d8, 0 }, { 0x0140, 3 },
		/* Tag 0 is the first and last tag in the single-image group. */
		{ 0x01b8, 1 }, { 0x01bc, 0 }, { 0x01c0, 0 }, { 0x01c4, 0 },
		{ 0x01cc, 1 }, { 0x01c8, 1 },
	};

	/* 12 bytes per descriptor, four per indirect value, and one end marker. */
	_Static_assert((sizeof(writes) / sizeof(writes[0]) + 8) * 16 + 12 <=
		       SURFACE_CAMSV_QUEUE_BYTES, "register list exceeds workspace");
	count = sizeof(writes) / sizeof(writes[0]);
	memset(queue, 0, sizeof(*queue));
	for (i = 0; i < count + 8; i++) {
		__u32 value_offset = SURFACE_CAMSV_QUEUE_BYTES - (i + 1) * 4;
		__u64 value_dma = queue_dma + value_offset;
		__u32 offset, value;

		if (i < count) {
			offset = writes[i].offset;
			value = writes[i].value;
		} else {
			/* CAMSYS records the sequence for all eight tag slots. */
			offset = 0x057c + (i - count) * 0x40;
			value = sequence;
		}
		queue->words[value_offset / 4] = __cpu_to_le32(value);
		queue->words[3 * i] = __cpu_to_le32(CAMSV_A_DEST + offset);
		queue->words[3 * i + 1] = __cpu_to_le32((__u32)value_dma);
		queue->words[3 * i + 2] = __cpu_to_le32((__u32)(value_dma >> 32));
	}
	queue->words[3 * i] = __cpu_to_le32(0xc0000000);
	return (i + 1) * 12;
}

int surface_camsv_compose_rgb(struct camsv_queue *queue, __u64 queue_dma,
			     __u64 image_dma, __u32 width, __u32 height,
			     __u32 sequence)
{
	__u32 stride;
	__u64 payload_size;

	if (!queue || (queue_dma & 15) || (image_dma & 15) ||
	    queue_dma > DMA_LIMIT - SURFACE_CAMSV_QUEUE_BYTES || image_dma >= DMA_LIMIT)
		return -EINVAL;
	if (!((width == 1928 && height == 1092) || (width == 1920 && height == 1080)))
		return -EINVAL;
	stride = ((width * 10 / 8) + 15) & ~15U;
	payload_size = (__u64)stride * height;
	if (image_dma > DMA_LIMIT - payload_size)
		return -ERANGE;
	if (image_dma < queue_dma + SURFACE_CAMSV_QUEUE_BYTES &&
	    queue_dma < image_dma + payload_size)
		return -EINVAL;

	return compose_rgb(queue, queue_dma, image_dma, width, height, stride, sequence);
}
