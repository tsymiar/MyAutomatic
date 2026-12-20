/*
 *  V4L2 video capture example
 *
 *  This program can be used and distributed without restrictions.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <getopt.h>             /* getopt_long() */
#include <fcntl.h>              /* low-level i/o */
#include <unistd.h>
#include <errno.h>
#include <malloc.h>
#include <time.h>
#include <limits.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <asm/types.h>          /* videodev2.h */
#include <linux/videodev2.h>
#include <netinet/in.h>         /* socket */
#include <arpa/inet.h>

#define CLEAR(x) memset (&(x), 0, sizeof (x))

typedef enum {
    IO_METHOD_READ, IO_METHOD_MMAP, IO_METHOD_USERPTR,
} io_method;

struct buffer {
    void* start;
    size_t length;
};

typedef void (*Callback)(void*, const void*, int);

static char* dev_name = NULL;
static io_method io = IO_METHOD_MMAP;
static int fd = -1;
struct buffer* data_buff = NULL;
static unsigned int n_buffers = 0;

static int xioctl(int fd, int request, void* arg)
{
    int stat;
    do {
        stat = ioctl(fd, request, arg);
    } while (-1 == stat && EINTR == errno);
    return stat;
}

/* 所有错误出口统一释放设备与缓冲区 */
static void cleanup_resources(void)
{
    if (fd < 0)
        return;

    if (io == IO_METHOD_MMAP || io == IO_METHOD_USERPTR) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        xioctl(fd, VIDIOC_STREAMOFF, &type);
    }

    if (data_buff != NULL) {
        switch (io) {
        case IO_METHOD_READ:
            free(data_buff[0].start);
            break;
        case IO_METHOD_MMAP: {
            unsigned int i;
            for (i = 0; i < n_buffers; ++i)
                if (data_buff[i].start != NULL && data_buff[i].start != MAP_FAILED)
                    munmap(data_buff[i].start, data_buff[i].length);
            break;
        }
        case IO_METHOD_USERPTR: {
            unsigned int i;
            for (i = 0; i < n_buffers; ++i)
                free(data_buff[i].start);
            break;
        }
        }
        free(data_buff);
        data_buff = NULL;
    }
    n_buffers = 0;
    close(fd);
    fd = -1;
}

static void fatal_exit(void)
{
    cleanup_resources();
    exit(EXIT_FAILURE);
}

static void errno_exit(const char* s)
{
    fprintf(stderr, "%s error %d, %s\n", s, errno, strerror(errno));
    fatal_exit();
}

static void deal_image(Callback callback, void* flag, const void* _ptr, size_t size)
{
    if (callback != NULL && flag != NULL && size > 0
        && size <= (size_t)INT_MAX && _ptr != NULL)
        callback(flag, _ptr, (int)size);
}

static int read_frame(Callback callback, void* flag)
{
    struct v4l2_buffer buf;
    unsigned int i;

    switch (io) {
    case IO_METHOD_READ: {
        ssize_t rd;
        if (data_buff == NULL || data_buff[0].start == NULL
            || data_buff[0].length == 0)
            break;
        rd = read(fd, data_buff[0].start, data_buff[0].length); /*Flawfinder: ignore*/
        if (-1 == rd) {
            switch (errno) {
            case EAGAIN:
                return 0;
            case EIO:
                /* Could ignore EIO, see spec. */
                /* fall through */
            default:
                errno_exit("read");
            }
        }
        /* 只按实际读取长度回调, 二进制帧不补 NUL */
        if (rd <= 0) {
            fprintf(stderr, "read returned %zd\n", rd);
            break;
        }
        if ((size_t)rd > data_buff[0].length) {
            fprintf(stderr, "read out of range: %zd > %zu\n", rd, data_buff[0].length);
            break;
        }
        deal_image(callback, flag, data_buff[0].start, (size_t)rd);
        break;
    }

    case IO_METHOD_MMAP:
        CLEAR(buf);
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        if (-1 == xioctl(fd, VIDIOC_DQBUF, &buf)) {
            switch (errno) {
            case EAGAIN:
                return 0;
            case EIO:
                /* Could ignore EIO, see spec. */
                /* fall through */
            default:
                errno_exit("VIDIOC_DQBUF");
            }
        }
        if (buf.index >= n_buffers || data_buff[buf.index].start == NULL) {
            fprintf(stderr, "invalid DQBUF index: %u\n", buf.index);
            return -1;
        }
        deal_image(callback, flag, data_buff[buf.index].start, (size_t)buf.length);
        if (-1 == xioctl(fd, VIDIOC_QBUF, &buf))
            errno_exit("VIDIOC_QBUF");
        break;

    case IO_METHOD_USERPTR:
        CLEAR(buf);
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_USERPTR;
        if (-1 == xioctl(fd, VIDIOC_DQBUF, &buf)) {
            switch (errno) {
            case EAGAIN:
                return 0;
            case EIO:
                /* Could ignore EIO, see spec. */
                /* fall through */
            default:
                errno_exit("VIDIOC_DQBUF");
            }
        }
        for (i = 0; i < n_buffers; ++i)
            if (buf.m.userptr == (unsigned long)data_buff[i].start
                && buf.length == data_buff[i].length)
                break;
        if (i >= n_buffers) {
            fprintf(stderr, "DQBUF userptr not matched\n");
            return -1;
        }
        deal_image(callback, flag, (void*)buf.m.userptr, (size_t)buf.length);
        if (-1 == xioctl(fd, VIDIOC_QBUF, &buf))
            errno_exit("VIDIOC_QBUF");
        break;
    }

    return 1;
}

static void mainloop(Callback callback, void* flag)
{
    unsigned int count;

    count = 100;

    while (count-- > 0) {
        for (;;) {
            fd_set fds;
            struct timeval tv;
            int stat;
            int frame_stat;

            if (fd < 0 || fd >= FD_SETSIZE) {
                fprintf(stderr, "invalid device fd for select: %d\n", fd);
                fatal_exit();
            }

            FD_ZERO(&fds);
            FD_SET(fd, &fds);

            /* Timeout. */
            tv.tv_sec = 2;
            tv.tv_usec = 0;

            stat = select(fd + 1, &fds, NULL, NULL, &tv);

            if (-1 == stat) {
                if (EINTR == errno)
                    continue;
                errno_exit("select");
            }

            if (0 == stat) {
                fprintf(stderr, "select timeout\n");
                fatal_exit();
            }

            if (flag == NULL)
                break;
            frame_stat = read_frame(callback, flag);
            if (frame_stat < 0)
                fatal_exit();
            if (frame_stat > 0)
                break;

            /* EAGAIN - continue select loop. */
        }
    }
}

static void end_capturing(void)
{
    enum v4l2_buf_type type;

    switch (io) {
    case IO_METHOD_READ:
        /* Nothing to do. */
        break;

    case IO_METHOD_MMAP:
    case IO_METHOD_USERPTR:
        type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (-1 == xioctl(fd, VIDIOC_STREAMOFF, &type))
            errno_exit("VIDIOC_STREAMOFF");
        break;
    }
}

static void start_capturing(void)
{
    unsigned int i;
    enum v4l2_buf_type type;

    switch (io) {
    case IO_METHOD_READ:
        /* Nothing to do. */
        break;

    case IO_METHOD_MMAP:
        for (i = 0; i < n_buffers; ++i) {
            struct v4l2_buffer buf;
            CLEAR(buf);
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf.memory = V4L2_MEMORY_MMAP;
            buf.index = i;
            if (-1 == xioctl(fd, VIDIOC_QBUF, &buf))
                errno_exit("VIDIOC_QBUF");
        }
        type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (-1 == xioctl(fd, VIDIOC_STREAMON, &type))
            errno_exit("VIDIOC_STREAMON");
        break;

    case IO_METHOD_USERPTR:
        for (i = 0; i < n_buffers; ++i) {
            struct v4l2_buffer buf;
            CLEAR(buf);
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf.memory = V4L2_MEMORY_USERPTR;
            buf.index = i;
            buf.m.userptr = (unsigned long)data_buff[i].start;
            buf.length = data_buff[i].length;
            if (-1 == xioctl(fd, VIDIOC_QBUF, &buf))
                errno_exit("VIDIOC_QBUF");
        }
        type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (-1 == xioctl(fd, VIDIOC_STREAMON, &type))
            errno_exit("VIDIOC_STREAMON");
        break;
    }
}

static void uninit_device(void)
{
    unsigned int i;

    switch (io) {
    case IO_METHOD_READ:
        free(data_buff[0].start);
        break;
    case IO_METHOD_MMAP:
        for (i = 0; i < n_buffers; ++i)
            if (-1 == munmap(data_buff[i].start, data_buff[i].length))
                errno_exit("munmap");
        break;
    case IO_METHOD_USERPTR:
        for (i = 0; i < n_buffers; ++i)
            free(data_buff[i].start);
        break;
    }
    free(data_buff);
    data_buff = NULL;
}

static void init_read(unsigned int buffer_size)
{
    data_buff = calloc(1, sizeof(*data_buff));
    if (!data_buff) {
        fprintf(stderr, "Out of memory\n");
        fatal_exit();
    }
    data_buff[0].length = buffer_size;
    data_buff[0].start = malloc(buffer_size);
    if (!data_buff[0].start) {
        fprintf(stderr, "Out of memory\n");
        fatal_exit();
    }
}

static void init_mmap(void)
{
    struct v4l2_requestbuffers req;

    CLEAR(req);
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;

    if (-1 == xioctl(fd, VIDIOC_REQBUFS, &req)) {
        if (EINVAL == errno) {
            fprintf(stderr, "%s does not support memory mapping\n", dev_name);
            fatal_exit();
        } else {
            errno_exit("VIDIOC_REQBUFS");
        }
    }

    if (req.count < 2) {
        fprintf(stderr, "Insufficient buffer memory on %s\n", dev_name);
        fatal_exit();
    }

    data_buff = calloc(req.count, sizeof(*data_buff));
    if (!data_buff) {
        fprintf(stderr, "Out of memory\n");
        fatal_exit();
    }

    for (n_buffers = 0; n_buffers < req.count; ++n_buffers) {
        struct v4l2_buffer buf;
        CLEAR(buf);
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = n_buffers;

        if (-1 == xioctl(fd, VIDIOC_QUERYBUF, &buf))
            errno_exit("VIDIOC_QUERYBUF");

        data_buff[n_buffers].length = buf.length;
        data_buff[n_buffers].start = mmap(NULL, buf.length,
            PROT_READ | PROT_WRITE, MAP_SHARED, fd, buf.m.offset);
        if (MAP_FAILED == data_buff[n_buffers].start)
            errno_exit("mmap");
    }
}

void set2pow(unsigned int* val)
{
    unsigned int n;

    if (val == NULL)
        return;
    n = *val;
    if (n == 0) {
        *val = 0;
        return;
    }
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    *val = n - (n >> 1);
}

static void init_userp(unsigned int buffer_size)
{
    struct v4l2_requestbuffers req;
    unsigned int page_size;
    unsigned int buf_count;
    uint64_t aligned_size;

    page_size = getpagesize();
    aligned_size = ((uint64_t)buffer_size + page_size - 1)
        & ~((uint64_t)page_size - 1);
    if (aligned_size > UINT_MAX) {
        fprintf(stderr, "buffer size overflow: %llu\n",
            (unsigned long long)aligned_size);
        fatal_exit();
    }
    buffer_size = (unsigned int)aligned_size;

    CLEAR(req);
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_USERPTR;

    if (-1 == xioctl(fd, VIDIOC_REQBUFS, &req)) {
        if (EINVAL == errno) {
            fprintf(stderr, "%s does not support user pointer i/o\n", dev_name);
            fatal_exit();
        } else {
            errno_exit("VIDIOC_REQBUFS");
        }
    }

    if (req.count == 0 || req.count > 4) {
        fprintf(stderr, "Invalid buffer count: %u\n", req.count);
        fatal_exit();
    }
    buf_count = req.count;

    data_buff = calloc(buf_count, sizeof(*data_buff));
    if (!data_buff) {
        fprintf(stderr, "Out of memory\n");
        fatal_exit();
    }

    for (n_buffers = 0; n_buffers < buf_count; ++n_buffers) {
        set2pow(&buffer_size);
        if (buffer_size == 0) {
            fprintf(stderr, "invalid buffer size\n");
            fatal_exit();
        }
        data_buff[n_buffers].length = buffer_size;
        int align_err = posix_memalign(&data_buff[n_buffers].start,
            page_size, buffer_size);
        if (align_err != 0) {
            fprintf(stderr, "posix_memalign: %s\n", strerror(align_err));
            fatal_exit();
        }
    }
}

static void init_device(void)
{
    struct v4l2_capability cap;
    struct v4l2_cropcap cropcap;
    struct v4l2_crop crop;
    struct v4l2_format fmt;
    uint64_t min_size;

    if (-1 == xioctl(fd, VIDIOC_QUERYCAP, &cap)) {
        if (EINVAL == errno) {
            fprintf(stderr, "%s is no V4L2 device\n", dev_name);
            fatal_exit();
        } else {
            errno_exit("VIDIOC_QUERYCAP");
        }
    }

    if (!(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE)) {
        fprintf(stderr, "%s is no video capture device\n", dev_name);
        fatal_exit();
    }

    switch (io) {
    case IO_METHOD_READ:
        if (!(cap.capabilities & V4L2_CAP_READWRITE)) {
            fprintf(stderr, "%s does not support read i/o\n", dev_name);
            fatal_exit();
        }
        break;
    case IO_METHOD_MMAP:
    case IO_METHOD_USERPTR:
        if (!(cap.capabilities & V4L2_CAP_STREAMING)) {
            fprintf(stderr, "%s does not support streaming i/o\n", dev_name);
            fatal_exit();
        }
        break;
    }

    /* Select video input, video standard and tune here. */

    CLEAR(cropcap);
    cropcap.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (0 == xioctl(fd, VIDIOC_CROPCAP, &cropcap)) {
        crop.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        crop.c = cropcap.defrect; /* reset to default */
        if (-1 == xioctl(fd, VIDIOC_S_CROP, &crop)) {
            switch (errno) {
            case EINVAL:
                /* Cropping not supported. */
                break;
            default:
                /* Errors ignored. */
                break;
            }
        }
    } else {
        /* Errors ignored. */
    }

    CLEAR(fmt);
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = 640;
    fmt.fmt.pix.height = 480;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    fmt.fmt.pix.field = V4L2_FIELD_INTERLACED;

    if (-1 == xioctl(fd, VIDIOC_S_FMT, &fmt))
        errno_exit("VIDIOC_S_FMT");

    /* Note VIDIOC_S_FMT may change width and height. */

    /* Buggy driver paranoia. */
    min_size = (uint64_t)fmt.fmt.pix.width * 2;
    if (min_size > UINT32_MAX) {
        fprintf(stderr, "image size overflow\n");
        fatal_exit();
    }
    if (fmt.fmt.pix.bytesperline < min_size)
        fmt.fmt.pix.bytesperline = (__u32)min_size;
    min_size = (uint64_t)fmt.fmt.pix.bytesperline * fmt.fmt.pix.height;
    if (min_size > UINT32_MAX) {
        fprintf(stderr, "image size overflow\n");
        fatal_exit();
    }
    if (fmt.fmt.pix.sizeimage < min_size)
        fmt.fmt.pix.sizeimage = (__u32)min_size;

    switch (io) {
    case IO_METHOD_READ:
        init_read(fmt.fmt.pix.sizeimage);
        break;
    case IO_METHOD_MMAP:
        init_mmap();
        break;
    case IO_METHOD_USERPTR:
        init_userp(fmt.fmt.pix.sizeimage);
        break;
    }
}

static void close_device(void)
{
    if (-1 == close(fd))
        errno_exit("close");
    fd = -1;
}

static void open_device(void)
{
    struct stat st;

    if (-1 == stat(dev_name, &st)) {
        fprintf(stderr, "Cannot identify '%s': %d, %s\n", dev_name, errno,
            strerror(errno));
        fatal_exit();
    }

    if (!S_ISCHR(st.st_mode)) {
        fprintf(stderr, "%s is no device\n", dev_name);
        fatal_exit();
    }

    fd = open(dev_name, O_RDWR /* required */ | O_NONBLOCK, 0);
    if (-1 == fd) {
        fprintf(stderr, "Cannot open '%s': %d, %s\n", dev_name, errno,
            strerror(errno));
        fatal_exit();
    }
}

static void routine(Callback callback, void* flag)
{
    if (dev_name == NULL)
        dev_name = "/dev/video0";

    open_device();
    init_device();
    start_capturing();
    mainloop(callback, flag);
    end_capturing();
    uninit_device();
    close_device();
}

void save_file(void* fp, const void* buf, int size)
{
    FILE* stream = (FILE*)fp;
    const char* p = (const char*)buf;
    size_t left = (size > 0) ? (size_t)size : 0;

    while (left > 0) {
        size_t n = fwrite(p, 1, left, stream);
        if (n == 0) {
            if (ferror(stream))
                perror("fwrite");
            break;
        }
        p += n;
        left -= n;
    }
}

void send_data(void* fp, const void* buf, int size)
{
    int sock = *((int*)fp);
    const char* p = (const char*)buf;
    size_t left = (size > 0) ? (size_t)size : 0;

    while (left > 0) {
        ssize_t n = send(sock, p, left, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            perror("send");
            break;
        }
        if (n == 0)
            break;
        p += n;
        left -= (size_t)n;
    }
}

void us_sleep(unsigned long us)
{
    struct timespec ns_sleep;
    ns_sleep.tv_sec = us / 1000000ul;
    ns_sleep.tv_nsec = (us % 1000000ul) * 1000ul;
    nanosleep(&ns_sleep, 0);
}

void socket_routine(const char* ip, int port)
{
    const uint64_t maxTimes = 100;
    struct sockaddr_in srvaddr;
    uint64_t times = 0;
    int addrreuse = 0;
    int sock = socket(AF_INET, SOCK_STREAM, 0);

    if (sock < 0) {
        perror("socket");
        return;
    }

    CLEAR(srvaddr);
    srvaddr.sin_family = AF_INET;
    srvaddr.sin_port = htons(port);
    srvaddr.sin_addr.s_addr = inet_addr(ip);

    if (-1 == setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
        &addrreuse, sizeof(addrreuse))) {
        perror("setsockopt SO_REUSEADDR");
        close(sock);
        return;
    }

    while (connect(sock, (struct sockaddr*)&srvaddr, sizeof(srvaddr)) == (-1)) {
        if (times >= maxTimes) {
            fprintf(stderr, "connect retry failed after %llu times: %s\n",
                (unsigned long long)times,
                (errno != 0 ? strerror(errno) : "No error"));
            close(sock);
            return;
        }
        {
            uint64_t delay_us = 100ULL << (times < 20 ? times : 20);
            if (delay_us > 60000000ULL)
                delay_us = 60000000ULL;
            us_sleep((unsigned long)delay_us);
        }
        times++;
    }
    routine(send_data, &sock);
    close(sock);
}

void local_routine(char* name)
{
    const char* filename = name;
    FILE* fp;

    if (filename == NULL) {
        fprintf(stderr, "Invalid output filename\n");
        return;
    }
    fp = fopen(filename, "w+");
    if (fp == NULL) {
        perror("fopen");
        return;
    }
    routine(save_file, fp);
    fclose(fp);
}

static void usage(FILE* fp, int argc, char** argv)
{
    (void)argc;
    fprintf(fp, "Usage: %s [options]\n"
        "Options:\n"
        "-d | --device name   Video device name [/dev/video0]\n"
        "-f | --file          Save video file to local [filename]\n"
        "-h | --help          Print this message\n"
        "-m | --mmap          Use memory mapped buffers\n"
        "-r | --read          Use read() calls\n"
        "-s | --socket        Run as socket client send data to server [ip:port]\n"
        "-u | --userp         Use application allocated buffers\n"
        "", argv[0]);
}

static const char short_options[] = "d:f:hmrs:u";

static const struct option long_options[] = {
    { "device", required_argument, NULL, 'd' },
    { "file", required_argument, NULL, 'f' },
    { "help", no_argument, NULL, 'h' },
    { "mmap", no_argument, NULL, 'm' },
    { "read", no_argument, NULL, 'r' },
    { "socket", required_argument, NULL, 's' },
    { "userp", no_argument, NULL, 'u' },
    { 0, 0, 0, 0 }
};

int IPv4_verify(char* arg, char* ip, int* port)
{
    char* s;
    long v[5];
    int i;

    if (arg == NULL || ip == NULL || port == NULL)
        return -1;

    for (i = 0; i < 5; ++i) {
        errno = 0;
        v[i] = strtol(arg, &s, 10);
        if (errno != 0 || s == arg)
            return -2;
        arg = s;
        if (i < 4) {
            if (*arg != '.')
                return -2;
            arg++;
        }
    }
    if (*arg != '\0')
        return -2;
    if (v[0] < 0 || v[0] > 255 || v[1] < 0 || v[1] > 255 ||
        v[2] < 0 || v[2] > 255 || v[3] < 0 || v[3] > 255 ||
        v[4] <= 0 || v[4] > 65535)
        return -2;

    snprintf(ip, INET_ADDRSTRLEN, "%ld.%ld.%ld.%ld",
        v[0], v[1], v[2], v[3]);
    *port = (int)v[4];
    return 0;
}

void video_capture(int argc, char* argv[])
{
    char ip[INET_ADDRSTRLEN];
    int port;
    for (;;) {
        int long_index;
        int opt_cmd = getopt_long(argc, argv, short_options, long_options, &long_index);

        switch (opt_cmd) {
        case 0: /* getopt_long() flag */
            break;
        case 'd':
            dev_name = optarg;
            break;
        case 'f':
            local_routine(optarg);
            break;
        case -1:
        case 'h':
            usage(stdout, argc, argv);
            exit(EXIT_SUCCESS);
        case 'm':
            io = IO_METHOD_MMAP;
            break;
        case 'r':
            io = IO_METHOD_READ;
            break;
        case 's':
            if (IPv4_verify(optarg, ip, &port) == 0)
                socket_routine(ip, port);
            break;
        case 'u':
            io = IO_METHOD_USERPTR;
            break;
        default:
            usage(stderr, argc, argv);
            exit(EXIT_FAILURE);
        }
    }
    exit(EXIT_SUCCESS);
}
