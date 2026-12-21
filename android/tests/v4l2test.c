/* R11 camera bring-up: list a V4L2 capture device's formats and sizes, stream
 * NV12 through MMAP buffers, report the frame rate and save the last frame.
 *   v4l2test /dev/videoN                      list
 *   v4l2test /dev/videoN W H FRAMES OUT.nv12  stream and save */
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do r = ioctl(fd, req, arg); while (r < 0 && errno == EINTR);
    return r;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void list(int fd)
{
    struct v4l2_capability cap = {0};
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0)
        printf("driver %s card \"%s\" bus %s caps %#x\n", cap.driver, cap.card, cap.bus_info,
               cap.device_caps);
    for (struct v4l2_fmtdesc f = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
         xioctl(fd, VIDIOC_ENUM_FMT, &f) == 0; f.index++) {
        printf("format %.4s \"%s\"\n", (char *)&f.pixelformat, f.description);
        for (struct v4l2_frmsizeenum s = {.pixel_format = f.pixelformat};
             xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &s) == 0; s.index++) {
            if (s.type != V4L2_FRMSIZE_TYPE_DISCRETE) {
                printf("  sizes %ux%u..%ux%u\n", s.stepwise.min_width, s.stepwise.min_height,
                       s.stepwise.max_width, s.stepwise.max_height);
                break;
            }
            printf("  %ux%u", s.discrete.width, s.discrete.height);
            struct v4l2_frmivalenum iv = {.pixel_format = f.pixelformat,
                                          .width = s.discrete.width,
                                          .height = s.discrete.height};
            if (xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &iv) == 0 &&
                iv.type == V4L2_FRMIVAL_TYPE_DISCRETE)
                printf(" @ %u/%u s", iv.discrete.numerator, iv.discrete.denominator);
            printf("\n");
        }
    }
    for (struct v4l2_queryctrl q = {.id = V4L2_CTRL_FLAG_NEXT_CTRL};
         xioctl(fd, VIDIOC_QUERYCTRL, &q) == 0; q.id |= V4L2_CTRL_FLAG_NEXT_CTRL)
        printf("control %#x \"%s\" %d..%d default %d\n", q.id, q.name, q.minimum, q.maximum,
               q.default_value);
}

int main(int argc, char **argv)
{
    if (argc != 2 && argc != 6) {
        fprintf(stderr, "usage: %s DEV [W H FRAMES OUT]\n", argv[0]);
        return 2;
    }
    int fd = open(argv[1], O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror(argv[1]);
        return 1;
    }
    if (argc == 2) {
        list(fd);
        return 0;
    }
    const unsigned w = atoi(argv[2]), h = atoi(argv[3]), frames = atoi(argv[4]);
    struct v4l2_format fmt = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    fmt.fmt.pix.width = w;
    fmt.fmt.pix.height = h;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) {
        perror("S_FMT");
        return 1;
    }
    printf("format %ux%u %.4s stride %u size %u\n", fmt.fmt.pix.width, fmt.fmt.pix.height,
           (char *)&fmt.fmt.pix.pixelformat, fmt.fmt.pix.bytesperline, fmt.fmt.pix.sizeimage);

    struct v4l2_requestbuffers rb = {.count = 4, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
                                     .memory = V4L2_MEMORY_MMAP};
    if (xioctl(fd, VIDIOC_REQBUFS, &rb) < 0) {
        perror("REQBUFS");
        return 1;
    }
    void *mem[16];
    size_t len[16];
    for (unsigned i = 0; i < rb.count && i < 16; i++) {
        struct v4l2_buffer b = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
                                .index = i};
        if (xioctl(fd, VIDIOC_QUERYBUF, &b) < 0) {
            perror("QUERYBUF");
            return 1;
        }
        len[i] = b.length;
        mem[i] = mmap(NULL, b.length, PROT_READ, MAP_SHARED, fd, b.m.offset);
        if (mem[i] == MAP_FAILED) {
            perror("mmap");
            return 1;
        }
        if (xioctl(fd, VIDIOC_QBUF, &b) < 0) {
            perror("QBUF");
            return 1;
        }
    }
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    double t0 = now();
    if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
        perror("STREAMON");
        return 1;
    }
    printf("streaming (start %.0f ms)\n", (now() - t0) * 1e3);
    double first = 0;
    int last = -1;
    unsigned got = 0;
    while (got < frames) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, 5000) <= 0) {
            fprintf(stderr, "no frame within 5 s after %u frames\n", got);
            break;
        }
        struct v4l2_buffer b = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
        if (xioctl(fd, VIDIOC_DQBUF, &b) < 0) {
            perror("DQBUF");
            break;
        }
        if (!got)
            first = now(), printf("first frame after %.0f ms, %u bytes\n", (first - t0) * 1e3,
                                  b.bytesused);
        got++;
        if (got == frames) {
            last = b.index;
            break;
        }
        xioctl(fd, VIDIOC_QBUF, &b);
    }
    if (got > 1)
        printf("%u frames, %.1f fps\n", got, (got - 1) / (now() - first));
    if (last >= 0) {
        FILE *f = fopen(argv[5], "wb");
        if (f) {
            size_t n = (size_t)fmt.fmt.pix.bytesperline * h * 3 / 2;
            fwrite(mem[last], 1, n < len[last] ? n : len[last], f);
            fclose(f);
            printf("saved %s\n", argv[5]);
        }
    }
    xioctl(fd, VIDIOC_STREAMOFF, &type);
    return got == frames ? 0 : 1;
}
