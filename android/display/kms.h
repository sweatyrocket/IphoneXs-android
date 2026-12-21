// Minimal KMS presenter (raw DRM ioctls, no libdrm): one dumb XRGB8888
// scanout buffer on the first connected connector, damage flushed with
// DIRTYFB.  Works with simpledrm (iPhone XS) and virtio-gpu (VM rehearsal).
#pragma once
#include <stddef.h>
#include <stdint.h>

struct a3_kms {
    int fd;
    uint32_t conn_id, crtc_id, fb_id, handle;
    uint32_t width, height, pitch;
    uint32_t fourcc; /* DRM_FORMAT_XRGB2101010 when the scanout takes it, else XRGB8888 */
    uint64_t size;
    uint8_t *map;
    char mode_name[32];
};

/* Returns 0 on success; on failure fills err (if non-NULL) and returns -1. */
int a3_kms_open(struct a3_kms *k, const char *path, char *err, size_t errcap);
/* Copies a w x h XRGB/ARGB8888 image (src_stride bytes per row) to the
 * scanout (clipped) and flushes it.  Returns 0 on success. */
int a3_kms_present(struct a3_kms *k, const void *src, uint32_t w, uint32_t h,
                   uint32_t src_stride);
/* Flush the whole scanout after drawing into k->map directly. */
int a3_kms_flush(struct a3_kms *k);
void a3_kms_close(struct a3_kms *k);
