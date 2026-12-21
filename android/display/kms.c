#define _GNU_SOURCE
#include "kms.h"

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r < 0 && (errno == EINTR || errno == EAGAIN));
    return r;
}

static int fail(char *err, size_t cap, const char *fmt, ...)
{
    if (err && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, cap, fmt, ap);
        va_end(ap);
    }
    return -1;
}

/* Two-pass GETRESOURCES/GETCONNECTOR helpers; arrays are malloc'd. */
static int get_resources(int fd, struct drm_mode_card_res *res, uint32_t **crtcs,
                         uint32_t **conns, uint32_t **encs)
{
    memset(res, 0, sizeof(*res));
    if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, res) < 0)
        return -1;
    *crtcs = calloc(res->count_crtcs + 1, sizeof(uint32_t));
    *conns = calloc(res->count_connectors + 1, sizeof(uint32_t));
    *encs = calloc(res->count_encoders + 1, sizeof(uint32_t));
    if (!*crtcs || !*conns || !*encs)
        return -1;
    res->crtc_id_ptr = (uintptr_t)*crtcs;
    res->connector_id_ptr = (uintptr_t)*conns;
    res->encoder_id_ptr = (uintptr_t)*encs;
    res->fb_id_ptr = 0;
    res->count_fbs = 0;
    return xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, res);
}

int a3_kms_open(struct a3_kms *k, const char *path, char *err, size_t errcap)
{
    memset(k, 0, sizeof(*k));
    k->fd = open(path, O_RDWR | O_CLOEXEC);
    if (k->fd < 0)
        return fail(err, errcap, "open %s: %s", path, strerror(errno));
    /* Become master explicitly (first opener usually is). */
    (void)xioctl(k->fd, DRM_IOCTL_SET_MASTER, NULL);
    uint64_t has_dumb = 0;
    struct drm_get_cap cap = { .capability = DRM_CAP_DUMB_BUFFER };
    if (xioctl(k->fd, DRM_IOCTL_GET_CAP, &cap) == 0)
        has_dumb = cap.value;
    if (!has_dumb)
        return fail(err, errcap, "no dumb buffer support");

    struct drm_mode_card_res res;
    uint32_t *crtcs = NULL, *conns = NULL, *encs = NULL;
    int rc = -1;
    if (get_resources(k->fd, &res, &crtcs, &conns, &encs) < 0) {
        fail(err, errcap, "GETRESOURCES: %s", strerror(errno));
        goto out;
    }
    struct drm_mode_modeinfo mode;
    memset(&mode, 0, sizeof(mode));
    uint32_t enc_id = 0, possible_crtcs = 0;
    for (uint32_t i = 0; i < res.count_connectors && !k->conn_id; i++) {
        struct drm_mode_get_connector c;
        memset(&c, 0, sizeof(c));
        c.connector_id = conns[i];
        if (xioctl(k->fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0)
            continue;
        if (c.connection != 1 || c.count_modes == 0)
            continue;
        struct drm_mode_modeinfo *modes = calloc(c.count_modes, sizeof(*modes));
        uint32_t *cencs = calloc(c.count_encoders + 1, sizeof(uint32_t));
        if (!modes || !cencs) {
            free(modes);
            free(cencs);
            continue;
        }
        uint32_t nm = c.count_modes, ne = c.count_encoders;
        memset(&c, 0, sizeof(c));
        c.connector_id = conns[i];
        c.count_modes = nm;
        c.modes_ptr = (uintptr_t)modes;
        c.count_encoders = ne;
        c.encoders_ptr = (uintptr_t)cencs;
        if (xioctl(k->fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) == 0 && c.count_modes) {
            uint32_t pick = 0;
            for (uint32_t m = 0; m < c.count_modes; m++)
                if (modes[m].type & DRM_MODE_TYPE_PREFERRED) {
                    pick = m;
                    break;
                }
            mode = modes[pick];
            k->conn_id = conns[i];
            enc_id = c.encoder_id ? c.encoder_id : (ne ? cencs[0] : 0);
        }
        free(modes);
        free(cencs);
    }
    if (!k->conn_id) {
        fail(err, errcap, "no connected connector with modes");
        goto out;
    }
    if (enc_id) {
        struct drm_mode_get_encoder e;
        memset(&e, 0, sizeof(e));
        e.encoder_id = enc_id;
        if (xioctl(k->fd, DRM_IOCTL_MODE_GETENCODER, &e) == 0) {
            k->crtc_id = e.crtc_id;
            possible_crtcs = e.possible_crtcs;
        }
    }
    for (uint32_t i = 0; !k->crtc_id && i < res.count_crtcs; i++)
        if (!possible_crtcs || (possible_crtcs & (1u << i)))
            k->crtc_id = crtcs[i];
    if (!k->crtc_id) {
        fail(err, errcap, "no CRTC");
        goto out;
    }
    k->width = mode.hdisplay;
    k->height = mode.vdisplay;
    snprintf(k->mode_name, sizeof(k->mode_name), "%s", mode.name);

    struct drm_mode_create_dumb cd = { .width = k->width, .height = k->height, .bpp = 32 };
    if (xioctl(k->fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0) {
        fail(err, errcap, "CREATE_DUMB %ux%u: %s", k->width, k->height, strerror(errno));
        goto out;
    }
    k->handle = cd.handle;
    k->pitch = cd.pitch;
    k->size = cd.size;
    struct drm_mode_fb_cmd2 fb;
    memset(&fb, 0, sizeof(fb));
    fb.width = k->width;
    fb.height = k->height;
    /* XRGB2101010 'XR30' first: the iPhone's simple-framebuffer is
     * x2r10g10b10, and simpledrm converted every XRGB8888 pixel on each
     * flush (~23 ms a frame, single-threaded).  A3_KMS_8888 forces 8888. */
    fb.pixel_format = getenv("A3_KMS_8888") ? 0x34325258u : 0x30335258u;
    fb.handles[0] = k->handle;
    fb.pitches[0] = k->pitch;
    if (xioctl(k->fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0) {
        fb.pixel_format = 0x34325258u; /* DRM_FORMAT_XRGB8888 'XR24' */
        if (xioctl(k->fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0) {
            fail(err, errcap, "ADDFB2: %s", strerror(errno));
            goto out;
        }
    }
    k->fourcc = fb.pixel_format;
    k->fb_id = fb.fb_id;
    struct drm_mode_map_dumb md = { .handle = k->handle };
    if (xioctl(k->fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0) {
        fail(err, errcap, "MAP_DUMB: %s", strerror(errno));
        goto out;
    }
    void *p = mmap(NULL, k->size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, (off_t)md.offset);
    if (p == MAP_FAILED) {
        fail(err, errcap, "mmap dumb: %s", strerror(errno));
        goto out;
    }
    k->map = p;
    memset(k->map, 0, k->size);
    struct drm_mode_crtc sc;
    memset(&sc, 0, sizeof(sc));
    sc.crtc_id = k->crtc_id;
    sc.fb_id = k->fb_id;
    sc.set_connectors_ptr = (uintptr_t)&k->conn_id;
    sc.count_connectors = 1;
    sc.mode = mode;
    sc.mode_valid = 1;
    if (xioctl(k->fd, DRM_IOCTL_MODE_SETCRTC, &sc) < 0) {
        fail(err, errcap, "SETCRTC: %s", strerror(errno));
        goto out;
    }
    rc = 0;
out:
    free(crtcs);
    free(conns);
    free(encs);
    if (rc < 0)
        a3_kms_close(k);
    return rc;
}

int a3_kms_flush(struct a3_kms *k)
{
    struct drm_clip_rect clip = { 0, 0, (uint16_t)k->width, (uint16_t)k->height };
    struct drm_mode_fb_dirty_cmd d = {
        .fb_id = k->fb_id, .num_clips = 1, .clips_ptr = (uintptr_t)&clip,
    };
    /* ENOSYS: driver scans out directly and needs no flush. */
    if (xioctl(k->fd, DRM_IOCTL_MODE_DIRTYFB, &d) < 0 && errno != ENOSYS)
        return -1;
    return 0;
}

int a3_kms_present(struct a3_kms *k, const void *src, uint32_t w, uint32_t h,
                   uint32_t src_stride)
{
    if (!k->map)
        return -1;
    uint32_t cw = w < k->width ? w : k->width;
    uint32_t ch = h < k->height ? h : k->height;
    const uint8_t *s = src;
    for (uint32_t y = 0; y < ch; y++) {
        uint32_t *out = (uint32_t *)(k->map + (size_t)y * k->pitch);
        const uint32_t *in = (const uint32_t *)(s + (size_t)y * src_stride);
        if (k->fourcc != 0x30335258u) {
            memcpy(out, in, (size_t)cw * 4);
            continue;
        }
        for (uint32_t x = 0; x < cw; x++) {
            uint32_t r = (in[x] >> 16) & 0xff, g = (in[x] >> 8) & 0xff, b = in[x] & 0xff;
            out[x] = 0xc0000000u | ((r << 2 | r >> 6) << 20) | ((g << 2 | g >> 6) << 10) | (b << 2 | b >> 6);
        }
    }
    return a3_kms_flush(k);
}

void a3_kms_close(struct a3_kms *k)
{
    if (k->map)
        munmap(k->map, k->size);
    if (k->fb_id)
        (void)xioctl(k->fd, DRM_IOCTL_MODE_RMFB, &k->fb_id);
    if (k->handle) {
        struct drm_mode_destroy_dumb dd = { .handle = k->handle };
        (void)xioctl(k->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    if (k->fd > 0)
        close(k->fd);
    memset(k, 0, sizeof(*k));
    k->fd = -1;
}
