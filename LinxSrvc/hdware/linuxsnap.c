#ifndef _LINUX_SNAP_H_
#define _LINUX_SNAP_H_

#include <stdio.h>
#include <stdlib.h>      // stdio.h and stdlib.h are needed by perror function
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>       // O_RDWR
#include <unistd.h>
#include <errno.h>
#include <memory.h>
#include <string.h>
#include <sys/mman.h>    // unistd.h and sys/mman.h are needed by mmap function
#include <sys/select.h>
#include <stdbool.h>
#include <sys/ioctl.h>
#include <time.h>         // nanosleep
#if defined(__arm__) || defined(__aarch64__)
#include <bits/types/struct_timespec.h>
#include <bits/types/struct_timeval.h>
#endif
#include <linux/videodev2.h>// v4l2 API

#define DEFAULT_DEVICE "/dev/video0"
#define CLEAR(x) memset(&(x), 0, sizeof(x))

typedef struct _snap_struct {
    int v4l_fd;
    __u32 width;
    __u32 height;
    struct v4l2_capability capability;
    struct v4l2_fmtdesc fmtdesc;
    struct v4l2_format format;
    struct v4l2_buffer argp;
    struct v4l2_requestbuffers req;
    struct _st_buf {
        void* start;
        unsigned int size;
    }*buffer;
} snap_device;

typedef struct _st_image_pixel {
    unsigned int img_w;
    unsigned int img_h;
} image_pixel;

// public
int snap_init_dev(snap_device*, image_pixel, char*);
unsigned int snap_mapping_buffers(snap_device*, __u32);
int snap_set_buffer_queue(snap_device*, __u32);
int snap_save_image_frame(snap_device*, const char*);
int snap_close_dev(snap_device*);
// private
int snap_get_capability(snap_device*);
int snap_get_pixel_format(snap_device*);
int snap_set_pixel_format(snap_device*, image_pixel);
int snap_try_format(snap_device*, __u32);

static ssize_t write_full(int fd, const void* buf, size_t len)
{
    const char* p = (const char*)buf;
    size_t left = len;
    ssize_t total = 0;

    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            perror("write");
            return -1;
        }
        if (n == 0)
            break;
        p += n;
        left -= (size_t)n;
        total += n;
    }
    return total;
}

int snap_init_dev(snap_device* snap_dev, image_pixel img_size, char* device)
{
    int val;

    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return -1;
    }
    memset(snap_dev, 0, sizeof(*snap_dev));
    snap_dev->v4l_fd = -1;
    if (device == NULL)
        device = (char*)DEFAULT_DEVICE;
    snap_dev->v4l_fd = open(device, O_RDWR /*| O_NONBLOCK*//*Resource temporarily unavailable*/);
    if (snap_dev->v4l_fd < 0) {
        perror("snap_init_dev open fail!");
        return -2;
    }
    if (snap_get_capability(snap_dev)) {
        close(snap_dev->v4l_fd);
        snap_dev->v4l_fd = -1;
        return -3;
    }
    if (snap_get_pixel_format(snap_dev) <= 0) {
        close(snap_dev->v4l_fd);
        snap_dev->v4l_fd = -1;
        return -4;
    }
    val = snap_set_pixel_format(snap_dev, img_size);
    if (val < 0) {
        close(snap_dev->v4l_fd);
        snap_dev->v4l_fd = -1;
    }
    return val;
}

int snap_get_capability(snap_device* snap_dev)
{
    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return -1;
    }
    if (ioctl(snap_dev->v4l_fd, VIDIOC_QUERYCAP, &snap_dev->capability) < 0) {
        perror("snap_get_capability fail");
        return -1;
    }
    fprintf(stdout, "VideoCaptureDevice: [%s]\nCardName: %s\nBusinfo: %s\nVersion: %u.%u.%u\n",
        snap_dev->capability.driver, snap_dev->capability.card, snap_dev->capability.bus_info,
        (snap_dev->capability.version >> 16) & 0XFF, (snap_dev->capability.version >> 8) & 0xFF,
        snap_dev->capability.version & 0xff);
    return 0;
}

int snap_get_pixel_format(snap_device* snap_dev)
{
    int saved_fd;

    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return -1;
    }
    saved_fd = snap_dev->v4l_fd;
    memset(snap_dev, 0, sizeof(*snap_dev));
    snap_dev->v4l_fd = saved_fd;

    snap_dev->fmtdesc.index = 0;
    snap_dev->fmtdesc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    while (ioctl(snap_dev->v4l_fd, VIDIOC_ENUM_FMT, &snap_dev->fmtdesc) != -1) {
        fprintf(stdout, "\t%d. %s", snap_dev->fmtdesc.index + 1, snap_dev->fmtdesc.description);
        if (snap_dev->fmtdesc.pixelformat & snap_dev->format.fmt.pix.pixelformat) {
            fprintf(stdout, " (fourcc&pixfmt).");
        }
        snap_dev->fmtdesc.index++;
        fprintf(stdout, "\n");
        struct timespec nap = { 0, 1000 * 1000 }; // 1ms
        nanosleep(&nap, NULL);
    }
    if (errno != EINVAL) {
        perror("snap_get_pixel_format VIDIOC_ENUM_FMT fail");
        return -1;
    }
    return (int)snap_dev->fmtdesc.index;
}

int snap_set_pixel_format(snap_device* snap_dev, image_pixel img_size)
{
    int val;

    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return -1;
    }
    memset(&snap_dev->format, 0, sizeof(snap_dev->format));
    snap_dev->format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    snap_dev->format.fmt.pix.width = img_size.img_w;
    snap_dev->format.fmt.pix.height = img_size.img_h;
    snap_dev->format.fmt.pix.field = V4L2_FIELD_INTERLACED;
    snap_dev->format.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
    val = ioctl(snap_dev->v4l_fd, VIDIOC_S_FMT, &snap_dev->format);
    if (val < 0) {
        perror("snap_set_pixel_format VIDIOC_S_FMT fail");
        return val;
    }
    snap_dev->width = snap_dev->format.fmt.pix.width;
    snap_dev->height = snap_dev->format.fmt.pix.height;
    fprintf(stdout,
        "CurrentDataFormat information:\n\twidth = %d\n\theight = %d\n\tbytesperline = %d\n\tsizeimage = %d\n"
        "\tpixelformat = %d\n",
        snap_dev->width, snap_dev->height,
        snap_dev->format.fmt.pix.bytesperline, snap_dev->format.fmt.pix.sizeimage,
        snap_dev->format.fmt.pix.pixelformat);
    return val;
}

int snap_try_format(snap_device* snap_dev, __u32 format)
{
    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return -1;
    }
    if (snap_dev->v4l_fd < 0) {
        fprintf(stderr, "Error using device(%d)!\n", snap_dev->v4l_fd);
        return -1;
    }
    snap_dev->format.fmt.pix.pixelformat = format;
    if ((ioctl(snap_dev->v4l_fd, VIDIOC_TRY_FMT, &snap_dev->format) == -1) && (errno == EINVAL)) {
        perror("Pixel format not support");
        return -2;
    }
    return 0;
}

int snap_request_buffers(snap_device* snap_dev, __u32 count)
{
    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return -1;
    }
    snap_dev->req.count = count;
    snap_dev->req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    snap_dev->req.memory = V4L2_MEMORY_MMAP;
    if (-1 == ioctl(snap_dev->v4l_fd, VIDIOC_REQBUFS, &snap_dev->req)) {
        perror("snap_request_buffers VIDIOC_REQBUFS fail");
        return 0;
    }
    snap_dev->buffer = (struct _st_buf*)calloc(snap_dev->req.count, sizeof(*snap_dev->buffer));
    if (snap_dev->buffer == NULL) {
        perror("calloc buffer fail");
        return 0;
    }
    return (int)snap_dev->req.count;
}

unsigned int snap_mapping_buffers(snap_device* snap_dev, __u32 count)
{
    unsigned int i = 0;
    int reqcount;

    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return 0;
    }
    reqcount = snap_request_buffers(snap_dev, count);
    if (reqcount <= 0 || snap_dev->buffer == NULL)
        return 0;

    for (i = 0; i < (unsigned int)reqcount; ++i) {
        CLEAR(snap_dev->argp);
        snap_dev->argp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        snap_dev->argp.memory = V4L2_MEMORY_MMAP;
        snap_dev->argp.index = i;
        // query buffer to get start of hardware address
        if (-1 == ioctl(snap_dev->v4l_fd, VIDIOC_QUERYBUF, &snap_dev->argp)) {
            perror("snap_mapping_buffers VIDIOC_QUERYBUF fail");
            goto fail;
        }
        snap_dev->buffer[i].size = snap_dev->argp.length;
        snap_dev->buffer[i].start = mmap(NULL,
            snap_dev->argp.length,
            PROT_READ | PROT_WRITE,
            MAP_SHARED,
            snap_dev->v4l_fd,
            snap_dev->argp.m.offset);
        if (MAP_FAILED == snap_dev->buffer[i].start) {
            snap_dev->buffer[i].start = NULL;
            perror("mmap fail");
            goto fail;
        }
    }
    return i;

fail:
    while (i > 0) {
        --i;
        if (snap_dev->buffer[i].start != NULL && snap_dev->buffer[i].start != MAP_FAILED)
            munmap(snap_dev->buffer[i].start, snap_dev->buffer[i].size);
    }
    free(snap_dev->buffer);
    snap_dev->buffer = NULL;
    return 0;
}

int snap_set_buffer_queue(snap_device* snap_dev, __u32 count)
{
    int set;

    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return -1;
    }
    for (set = 0; set < (int)count; set++) {
        CLEAR(snap_dev->argp);
        snap_dev->argp.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        snap_dev->argp.memory = V4L2_MEMORY_MMAP;
        snap_dev->argp.index = (unsigned)set;
        if (-1 == ioctl(snap_dev->v4l_fd, VIDIOC_QBUF, &snap_dev->argp)) {
            perror("snap_set_buffer_queue VIDIOC_QBUF fail");
            return -1;
        }
    }
    return set;
}

int snap_save_image_frame(snap_device* snap_dev, const char* prefix)
{
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fd_set fds;
    struct timeval timeout;
    int sel;
    unsigned int index;
    size_t to_write;
    char file[128];
    int n;
    int yuv;
    ssize_t written = 0;
    int rc = -1;
    unsigned int i;
    int requeue = 0;

    if (snap_dev == NULL) {
        fprintf(stderr, "snap_device is null!\n");
        return -1;
    }
    if (snap_dev->v4l_fd < 0 || snap_dev->buffer == NULL || snap_dev->req.count == 0) {
        fprintf(stderr, "invalid snap state\n");
        goto cleanup;
    }
    if (prefix == NULL || strnlen(prefix, sizeof(file)) >= sizeof(file) - 16) {
        fprintf(stderr, "invalid or too long prefix\n");
        goto cleanup;
    }

    CLEAR(snap_dev->argp);
    snap_dev->argp.type = type;
    snap_dev->argp.memory = V4L2_MEMORY_MMAP;
    if (-1 == ioctl(snap_dev->v4l_fd, VIDIOC_STREAMON, &type)) {
        perror("Start streaming I/O issue");
        goto cleanup;
    }

    FD_ZERO(&fds);
    FD_SET(snap_dev->v4l_fd, &fds);
    timeout.tv_sec = 0;
    timeout.tv_usec = 100000;
    sel = select(snap_dev->v4l_fd + 1, &fds, NULL, NULL, &timeout);
    if (sel < 0) {
        perror("select");
        goto cleanup;
    }
    if (sel == 0) {
        fprintf(stderr, "select timeout\n");
        goto cleanup;
    }

    CLEAR(snap_dev->argp);
    snap_dev->argp.type = type;
    snap_dev->argp.memory = V4L2_MEMORY_MMAP;
    if (-1 == ioctl(snap_dev->v4l_fd, VIDIOC_DQBUF, &snap_dev->argp)) {
        perror("snap_save_image_frame VIDIOC_DQBUF fail");
        goto cleanup;
    }
    index = snap_dev->argp.index;
    if (index >= snap_dev->req.count || snap_dev->buffer[index].start == NULL) {
        fprintf(stderr, "invalid DQBUF index: %u\n", index);
        requeue = 1;
        goto cleanup;
    }

    n = snprintf(file, sizeof(file), "%s_%u", prefix, index);
    if (n < 0 || (size_t)n >= sizeof(file)) {
        fprintf(stderr, "file name truncated\n");
        requeue = 1;
        goto cleanup;
    }

    yuv = open(file, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (yuv < 0) {
        perror("open output file fail");
        requeue = 1;
        goto cleanup;
    }
    to_write = snap_dev->argp.bytesused;
    if (to_write > snap_dev->buffer[index].size)
        to_write = snap_dev->buffer[index].size;
    written = write_full(yuv, snap_dev->buffer[index].start, to_write);
    if (written < 0)
        fprintf(stderr, "write picture to %s fail\n", file);
    else if ((size_t)written != to_write)
        fprintf(stderr, "write picture to %s incomplete\n", file);
    close(yuv);
    requeue = 1;
    rc = (int)written;

    if (-1 == ioctl(snap_dev->v4l_fd, VIDIOC_QBUF, &snap_dev->argp)) {
        perror("snap_save_image_frame VIDIOC_QBUF fail");
        rc = -3;
        goto cleanup;
    }
    requeue = 0;
    fprintf(stdout, "Save picture as [ %s ](0x%p).\n", file, snap_dev->buffer[index].start);

cleanup:
    if (requeue)
        ioctl(snap_dev->v4l_fd, VIDIOC_QBUF, &snap_dev->argp);
    ioctl(snap_dev->v4l_fd, VIDIOC_STREAMOFF, &type);
    for (i = 0; i < snap_dev->req.count; ++i)
        if (snap_dev->buffer[i].start != NULL && snap_dev->buffer[i].start != MAP_FAILED)
            munmap(snap_dev->buffer[i].start, snap_dev->buffer[i].size);
    free(snap_dev->buffer);
    snap_dev->buffer = NULL;
    return rc;
}

int snap_close_dev(snap_device* snap_dev)
{
    if (snap_dev == NULL || snap_dev->v4l_fd < 0) {
        fprintf(stdout, "Not valid to close device!\n");
        return -1;
    }
    if (close(snap_dev->v4l_fd) < 0) {
        perror("close device fail");
        return -1;
    }
    snap_dev->v4l_fd = -1;
    return 0;
}

int snap_image_test(const char* filename, unsigned int width, unsigned int height)
{
    snap_device snap_dev;
    image_pixel img_size = {
        .img_w = width,
        .img_h = height
    };
    int val;
    unsigned int mapped;

    val = snap_init_dev(&snap_dev, img_size, NULL);
    if (val < 0) {
        if (snap_dev.v4l_fd >= 0)
            snap_close_dev(&snap_dev);
        return val;
    }
    mapped = snap_mapping_buffers(&snap_dev, 4);
    if (mapped == 0) {
        snap_close_dev(&snap_dev);
        return -1;
    }
    if (snap_set_buffer_queue(&snap_dev, mapped) <= 0) {
        snap_close_dev(&snap_dev);
        return -1;
    }
    val = snap_save_image_frame(&snap_dev, filename);
    snap_close_dev(&snap_dev);
    if (val <= 0)
        return val < 0 ? val : -2;
    return 0;
}

#endif // _LINUX_SNAP_H_
