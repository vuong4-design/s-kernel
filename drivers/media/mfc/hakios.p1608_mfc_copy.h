#ifndef HAKIOS_P1608_MFC_COPY_H
#define HAKIOS_P1608_MFC_COPY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* P1608-v2: Strict bulk-plane eligibility check for NV12 copyout in frame_out().
 * A single plane copy of (rows * width) bytes is bit-exact and address-exact
 * equivalent to copying `rows` rows of `width` bytes ONLY when:
 *  - horizontal crop offset is 0 (for UV, crop_x & ~1u == 0),
 *  - width > 0 and rows > 0,
 *  - source stride == width AND destination stride == width (zero padding bytes
 *    between rows on either side, so no byte outside active pixels is ever
 *    read or overwritten),
 *  - total byte count rows * width does not overflow size_t.
 * Any mismatch falls back to the original row-by-row copyout loop unchanged. */
static inline bool
p1608_mfc_plane_bulk_ok(uint32_t crop_x, uint32_t width, uint32_t rows,
    uint32_t src_stride, uint32_t dst_stride, size_t *bytes_out)
{
	if (crop_x != 0u || width == 0u || rows == 0u) {
		return false;
	}
	if (src_stride != width || dst_stride != width) {
		return false;
	}
	uint64_t total = (uint64_t)rows * (uint64_t)width;
	if (total > (uint64_t)SIZE_MAX) {
		return false;
	}
	if (bytes_out != NULL) {
		*bytes_out = (size_t)total;
	}
	return true;
}

#endif
