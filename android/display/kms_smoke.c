// Offline VM smoke test for kms.c: static PID 1 that loads virtio-gpu
// (VM only), creates /dev/dri/card0, draws a test pattern and idles so the
// host can take a qemu screendump.  On the phone, kms.c talks to simpledrm.
#define _GNU_SOURCE
#include "kms.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static void insmod(const char *path, FILE *o)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    long r = fd < 0 ? -1 : syscall(SYS_finit_module, fd, "", 0);
    fprintf(o, "KMS-SMOKE insmod %s rc=%ld\n", path, r);
    if (fd >= 0)
        close(fd);
}

int main(void)
{
    mkdir("/proc", 0755); mount("proc", "/proc", "proc", 0, 0);
    mkdir("/sys", 0755); mount("sysfs", "/sys", "sysfs", 0, 0);
    mkdir("/dev", 0755); mount("tmpfs", "/dev", "tmpfs", 0, 0);
    mknod("/dev/console", S_IFCHR | 0600, makedev(5, 1));
    FILE *o = fopen("/dev/console", "w");
    if (!o) o = stdout;
    setvbuf(o, NULL, _IONBF, 0);
    insmod("/lib/modules/virtio_pci_modern_dev.ko", o);
    insmod("/lib/modules/virtio_pci.ko", o);
    insmod("/lib/modules/vkms.ko", o);
    char dev[32] = "";
    for (int i = 0; i < 100 && !dev[0]; i++) {
        FILE *f = fopen("/sys/class/drm/card0/dev", "r");
        if (f) { if (!fgets(dev, sizeof(dev), f)) dev[0] = 0; fclose(f); }
        if (!dev[0]) usleep(100000);
    }
    unsigned maj = 0, min = 0;
    if (sscanf(dev, "%u:%u", &maj, &min) != 2) {
        fprintf(o, "KMS-SMOKE FAIL no card0\n");
        for (;;) pause();
    }
    mkdir("/dev/dri", 0755);
    mknod("/dev/dri/card0", S_IFCHR | 0666, makedev(maj, min));
    struct a3_kms k;
    char err[160] = "";
    if (a3_kms_open(&k, "/dev/dri/card0", err, sizeof(err)) < 0) {
        fprintf(o, "KMS-SMOKE FAIL %s\n", err);
        for (;;) pause();
    }
    for (uint32_t y = 0; y < k.height; y++) {
        uint32_t *row = (uint32_t *)(k.map + (size_t)y * k.pitch);
        for (uint32_t x = 0; x < k.width; x++) {
            uint32_t r = x * 255 / k.width, g = y * 255 / k.height;
            uint32_t b = ((x / 64) ^ (y / 64)) & 1 ? 0xff : 0x40;
            row[x] = 0xff000000u | (r << 16) | (g << 8) | b;
        }
    }
    int fr = a3_kms_flush(&k);
    fprintf(o, "KMS-SMOKE PASS %ux%u pitch=%u mode=%s conn=%u crtc=%u flush=%d\n",
            k.width, k.height, k.pitch, k.mode_name, k.conn_id, k.crtc_id, fr);
    for (;;) pause();
}
