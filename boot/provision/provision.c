// R3 provisioning /init (RAM, one shot): replaces the iOS GPT on the iPhone
// XS's NVMe namespace 1 with the Android layout (gpt_logic.c) and writes the
// host's partition images, each verified by SHA-256 after a full read-back.
// iOS is removed: the whole of namespace 1 goes to Android.
//
// Refuses unless the disk is exactly the iOS layout recorded on the phone
// or an earlier A3 layout, and unless the kernel's NVMe write
// gate opens namespace 1 only.  Never touches namespaces 2-8.
//
// Host protocol on the USB ACM tty (big-endian lengths):
//   host->device  "A3PVIMG1" name[16] len u64 sha256[32] data[len]   (repeat)
//                 "A3PVDONE"
//   device->host  "A3PROV ..." text lines; "A3PROV RESULT PASS" at the end.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "gpt_logic.h"
#include "upload_logic.h"

#define GADGET "/sys/kernel/config/usb_gadget/a3prov"
#define DISK "/dev/nvme0n1"
#define CHUNK (4u << 20)

static int tty = -1;

static void say(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if (n > (int)sizeof(buf) - 1)
        n = sizeof(buf) - 1;
    int fd = tty >= 0 ? tty : 1;
    for (int off = 0; off < n;) {
        ssize_t w = write(fd, buf + off, (size_t)(n - off));
        if (w <= 0)
            break;
        off += (int)w;
    }
    int k = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (k >= 0) {
        (void)!write(k, buf, (size_t)n);
        close(k);
    }
}

static void idle(const char *why)
{
    say("A3PROV RESULT %s\n", why);
    say("A3PROV IDLE physical-restart-required\n");
    for (;;)
        pause();
}

static int write_file(const char *path, const char *v)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t n = write(fd, v, strlen(v));
    close(fd);
    return n == (ssize_t)strlen(v) ? 0 : -1;
}

static void msleep(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

static int wait_path(const char *p, int ms)
{
    for (int i = 0; i < ms / 50; i++) {
        if (access(p, F_OK) == 0)
            return 0;
        msleep(50);
    }
    return -1;
}

static int setup_gadget(void)
{
    if (mkdir(GADGET, 0755) < 0 && errno != EEXIST)
        return -1;
    if (write_file(GADGET "/idVendor", "0x05ac") < 0 ||
        write_file(GADGET "/idProduct", "0x4173") < 0 ||
        mkdir(GADGET "/strings/0x409", 0755) < 0 ||
        mkdir(GADGET "/configs/c.1", 0755) < 0 ||
        mkdir(GADGET "/configs/c.1/strings/0x409", 0755) < 0 ||
        write_file(GADGET "/strings/0x409/product", "Orchard Android A3 provision d321") < 0 ||
        write_file(GADGET "/strings/0x409/serialnumber", "a3prov") < 0 ||
        write_file(GADGET "/configs/c.1/strings/0x409/configuration", "A3 provisioning") < 0 ||
        write_file(GADGET "/configs/c.1/MaxPower", "100") < 0 ||
        mkdir(GADGET "/functions/acm.usb0", 0755) < 0 ||
        symlink(GADGET "/functions/acm.usb0", GADGET "/configs/c.1/acm.usb0") < 0)
        return -1;
    DIR *d = opendir("/sys/class/udc");
    if (!d)
        return -1;
    char udc[128] = "";
    int count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL)
        if (e->d_name[0] != '.' && ++count == 1)
            snprintf(udc, sizeof(udc), "%s", e->d_name);
    closedir(d);
    if (count != 1 || write_file(GADGET "/UDC", udc) < 0)
        return -1;
    return wait_path("/dev/ttyGS0", 10000);
}

static int read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len) {
        ssize_t n = read(fd, p, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int pwrite_full(int fd, const void *buf, size_t len, off_t off)
{
    const uint8_t *p = buf;
    while (len) {
        ssize_t n = pwrite(fd, p, len, off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n;
        off += n;
        len -= (size_t)n;
    }
    return 0;
}

static int pread_full(int fd, void *buf, size_t len, off_t off)
{
    uint8_t *p = buf;
    while (len) {
        ssize_t n = pread(fd, p, len, off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        p += n;
        off += n;
        len -= (size_t)n;
    }
    return 0;
}

static long long sysfs_ll(const char *path)
{
    char v[32] = "";
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t r = read(fd, v, sizeof(v) - 1);
    close(fd);
    return r > 0 ? strtoll(v, NULL, 10) : -1;
}

static int dmesg_has(const char *needle)
{
    static char buf[1 << 20];
    long n = syscall(SYS_syslog, 3, buf, (int)sizeof(buf) - 1);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    return strstr(buf, needle) != NULL;
}

static const struct a3_part *part_named(const char *name)
{
    for (int i = 0; i < A3_NPARTS; i++)
        if (!strcmp(A3_PARTS[i].name, name))
            return &A3_PARTS[i];
    return NULL;
}

/* Write len bytes from the tty to the partition, then read them back. */
static int write_image(int disk, const struct a3_part *p, uint64_t len, const uint8_t want[32])
{
    uint64_t cap = (p->last - p->first + 1) * GPT_LBS;
    if (len == 0 || len > cap) {
        say("A3PROV IMG %s FAIL size %llu cap %llu\n", p->name,
            (unsigned long long)len, (unsigned long long)cap);
        return -1;
    }
    uint8_t *buf = malloc(CHUNK);
    if (!buf)
        return -1;
    off_t base = (off_t)(p->first * GPT_LBS);
    struct sha256_ctx w, r;
    sha256_init(&w);
    time_t t0 = time(NULL);
    for (uint64_t done = 0; done < len;) {
        size_t n = len - done < CHUNK ? (size_t)(len - done) : CHUNK;
        if (read_full(tty, buf, n) < 0 || pwrite_full(disk, buf, n, base + (off_t)done) < 0) {
            say("A3PROV IMG %s FAIL io at %llu: %s\n", p->name, (unsigned long long)done, strerror(errno));
            free(buf);
            return -1;
        }
        sha256_update(&w, buf, n);
        done += n;
        if ((done / CHUNK) % 64 == 0 || done == len)
            say("A3PROV IMG %s %llu/%llu\n", p->name, (unsigned long long)done, (unsigned long long)len);
    }
    uint8_t got[32], back[32];
    sha256_final(&w, got);
    if (fsync(disk) < 0 || !upload_digest_equal(got, want)) {
        char h[65];
        upload_hex(got, h);
        say("A3PROV IMG %s FAIL stream sha %s\n", p->name, h);
        free(buf);
        return -1;
    }
    /* Read back from the device, past the page cache. */
    (void)ioctl(disk, BLKFLSBUF, 0);
    sha256_init(&r);
    for (uint64_t done = 0; done < len;) {
        size_t n = len - done < CHUNK ? (size_t)(len - done) : CHUNK;
        if (pread_full(disk, buf, n, base + (off_t)done) < 0) {
            say("A3PROV IMG %s FAIL readback: %s\n", p->name, strerror(errno));
            free(buf);
            return -1;
        }
        sha256_update(&r, buf, n);
        done += n;
    }
    sha256_final(&r, back);
    free(buf);
    char h[65];
    upload_hex(back, h);
    if (!upload_digest_equal(back, want)) {
        say("A3PROV IMG %s FAIL readback sha %s\n", p->name, h);
        return -1;
    }
    say("A3PROV IMG %s OK bytes=%llu sha256=%s secs=%lld\n", p->name,
        (unsigned long long)len, h, (long long)(time(NULL) - t0));
    return 0;
}

static int zero_range(int disk, uint64_t lba, uint64_t bytes, const char *what)
{
    uint8_t *z = calloc(1, CHUNK);
    if (!z)
        return -1;
    for (uint64_t done = 0; done < bytes;) {
        size_t n = bytes - done < CHUNK ? (size_t)(bytes - done) : CHUNK;
        if (pwrite_full(disk, z, n, (off_t)(lba * GPT_LBS + done)) < 0) {
            say("A3PROV ZERO %s FAIL %s\n", what, strerror(errno));
            free(z);
            return -1;
        }
        done += n;
    }
    free(z);
    if (fsync(disk) < 0)
        return -1;
    say("A3PROV ZERO %s OK lba=%llu bytes=%llu\n", what, (unsigned long long)lba,
        (unsigned long long)bytes);
    return 0;
}

int main(void)
{
    mkdir("/proc", 0755);
    mkdir("/sys", 0755);
    mkdir("/dev", 0755);
    mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    mount("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, NULL);
    mount("configfs", "/sys/kernel/config", "configfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    if (setup_gadget() < 0)
        idle("FAIL gadget");
    tty = open("/dev/ttyGS0", O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (tty < 0)
        idle("FAIL tty");
    struct termios t;
    if (tcgetattr(tty, &t) == 0) {
        cfmakeraw(&t);
        tcsetattr(tty, TCSANOW, &t);
    }
    msleep(2000);
    say("A3PROV READY\n");

    /* Preconditions: the provisioning write gate, the expected disk. */
    if (wait_path("/sys/block/nvme0n1", 20000) < 0)
        idle("FAIL no-nvme");
    msleep(1000);
    if (!dmesg_has("write gate: namespace 1 from LBA 0 writable") ||
        dmesg_has("write gate: namespace 2") || dmesg_has("write gate: namespace 3"))
        idle("FAIL write-gate-not-provisioning");
    long long lbs = sysfs_ll("/sys/block/nvme0n1/queue/logical_block_size");
    long long sectors = sysfs_ll("/sys/block/nvme0n1/size");
    if (lbs != GPT_LBS || sectors != (long long)(GPT_DISK_LBAS * (GPT_LBS / 512))) {
        say("A3PROV DISK lbs=%lld sectors=%lld\n", lbs, sectors);
        idle("FAIL disk-geometry");
    }
    int disk = open(DISK, O_RDWR | O_CLOEXEC);
    if (disk < 0)
        idle("FAIL disk-open");
    static uint8_t hdr[GPT_LBS], ent[GPT_ENTRY_LBAS * GPT_LBS];
    if (pread_full(disk, hdr, sizeof(hdr), GPT_LBS) < 0 ||
        pread_full(disk, ent, sizeof(ent), 2 * GPT_LBS) < 0)
        idle("FAIL gpt-read");
    enum gpt_kind kind = gpt_classify(hdr, ent);
    say("A3PROV GPT kind=%s\n", kind == GPT_IOS ? "ios" : kind == GPT_A3 ? "a3" : "unknown");
    if (kind == GPT_UNKNOWN)
        idle("FAIL unknown-gpt");

    if (kind == GPT_IOS) {
        static uint8_t prim[GPT_PRIMARY_BYTES], back[GPT_BACKUP_BYTES];
        gpt_build(prim, back);
        /* The old APFS container start (LBA 6-255) belongs to no partition
         * now; zero it so nothing on the disk looks like APFS any more. */
        if (pwrite_full(disk, back, sizeof(back), (off_t)(GPT_BACKUP_LBA * GPT_LBS)) < 0 ||
            pwrite_full(disk, prim, sizeof(prim), 0) < 0 || fsync(disk) < 0)
            idle("FAIL gpt-write");
        if (zero_range(disk, GPT_FIRST_USABLE, (A3_RUN_FIRST_LBA - GPT_FIRST_USABLE) * GPT_LBS,
                       "pre-partition") < 0)
            idle("FAIL zero");
        (void)ioctl(disk, BLKFLSBUF, 0);
        if (pread_full(disk, hdr, sizeof(hdr), GPT_LBS) < 0 ||
            pread_full(disk, ent, sizeof(ent), 2 * GPT_LBS) < 0 ||
            gpt_classify(hdr, ent) != GPT_A3)
            idle("FAIL gpt-readback");
        say("A3PROV GPT written and read back: a3\n");
    }
    if (ioctl(disk, BLKRRPART, 0) < 0)
        say("A3PROV BLKRRPART %s (partitions not needed by this program)\n", strerror(errno));

    say("A3PROV SEND\n");
    int got_metadata = 0;
    for (;;) {
        uint8_t magic[8];
        if (read_full(tty, magic, 8) < 0)
            idle("FAIL protocol-read");
        if (!memcmp(magic, "A3PVDONE", 8))
            break;
        if (memcmp(magic, "A3PVIMG1", 8))
            idle("FAIL protocol-magic");
        uint8_t h[16 + 8 + 32];
        if (read_full(tty, h, sizeof(h)) < 0)
            idle("FAIL protocol-header");
        char name[17];
        memcpy(name, h, 16);
        name[16] = 0;
        uint64_t len = 0;
        for (int i = 0; i < 8; i++)
            len = len << 8 | h[16 + i];
        const struct a3_part *p = part_named(name);
        if (!p || !strcmp(name, "userdata"))
            idle("FAIL protocol-partition");
        if (write_image(disk, p, len, h + 24) < 0)
            idle("FAIL image");
        got_metadata |= !strcmp(name, "metadata");
    }
    /* userdata: zeroed head, Android formats it (fstab formattable, with
     * /system's mke2fs).  metadata is mounted in first stage, whose ramdisk
     * has no mke2fs: the host sends a pre-formatted image; without one it is
     * zeroed as before. */
    const struct a3_part *md = part_named("metadata"), *ud = part_named("userdata");
    if ((!got_metadata &&
         zero_range(disk, md->first, (md->last - md->first + 1) * GPT_LBS, "metadata") < 0) ||
        zero_range(disk, ud->first, 64ull << 20, "userdata-head") < 0)
        idle("FAIL zero");
    close(disk);
    idle("PASS");
    return 0;
}
