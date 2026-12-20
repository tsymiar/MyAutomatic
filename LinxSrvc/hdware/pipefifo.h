#ifndef LINXSRVC_HDWARE_PIPEFIFO_H
#define LINXSRVC_HDWARE_PIPEFIFO_H

#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

struct PipeFifo {
    int value;
    long long flag;
    void* reserve;
    char a[0];
};

/* Fixed-width wire format: no pointers, padding or flexible array member. */
struct PipeFifoWire {
    int32_t value;
    int64_t flag;
};

static const char* const FIFO_FILE = "/tmp/fifo0";
/* FIFO messages carry this flag; the command-line flag only selects the mode. */
#define FIFO_MSG_FLAG 1
static int filedes[2] = { -1, -1 };

static inline int write_all(int fd, const void* buf, size_t len)
{
    const char* p = (const char*)buf;
    size_t left = len;
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        p += n;
        left -= (size_t)n;
    }
    return 0;
}

static inline int open_pipe()
{
    if (pipe(filedes) < 0) {
        perror("make pipe fail");
        filedes[0] = filedes[1] = -1;
        return -1;
    }
    return 0;
}

static inline int write_pipe(const struct PipeFifo* _pipe)
{
    struct PipeFifoWire wire;
    if (_pipe == NULL || filedes[1] < 0)
        return -1;
    wire.value = (int32_t)_pipe->value;
    wire.flag = (int64_t)_pipe->flag;
    if (write_all(filedes[1], &wire, sizeof(wire)) < 0) {
        perror("write pipe to filedes[1] fail");
        return -1;
    }
    return 0;
}

static inline struct PipeFifo read_pipe(struct PipeFifo* _pipe)
{
    struct PipeFifo pipe = { .value = 0, .flag = -1, .reserve = NULL };
    struct PipeFifoWire wire;
    char* p = (char*)&wire;
    size_t left = sizeof(wire);

    if (_pipe == NULL || filedes[0] < 0) {
        fprintf(stderr, "fifo pointer or read fd is invalid\n");
        return pipe;
    }
    while (left > 0) {
        ssize_t bytes = read(filedes[0], p, left); /*Flawfinder: ignore*/
        if (bytes < 0) {
            if (errno == EINTR)
                continue;
            perror("read pipe from filedes[0] fail");
            return pipe;
        }
        if (bytes == 0)
            break;
        p += bytes;
        left -= (size_t)bytes;
    }
    if (left != 0) {
        fprintf(stderr, "read pipe from filedes[0] incomplete\n");
        return pipe;
    }
    _pipe->value = (int)wire.value;
    _pipe->flag = (long long)wire.flag;
    _pipe->reserve = NULL;
    return *_pipe;
}

static inline int write_fifo(const struct PipeFifo* fifo)
{
    int fio;
    struct PipeFifoWire wire;
    struct stat status;

    if (fifo == NULL)
        return -1;

    if (lstat(FIFO_FILE, &status) == 0) {
        if (!S_ISFIFO(status.st_mode)) {
            fprintf(stderr, "'%s' is not a fifo.\n", FIFO_FILE);
            return -1;
        }
    } else if (errno != ENOENT) {
        perror("lstat fifo fail");
        return -1;
    } else if (mkfifo(FIFO_FILE, 0600) < 0) {
        perror("mkfifo fail");
        return -3;
    }

    fio = open(FIFO_FILE, O_WRONLY | O_NOFOLLOW);
    if (fio < 0) {
        if (errno == EINTR) {
            fprintf(stderr, "fifo '%s' open interrupted.\n", FIFO_FILE);
        } else {
            perror("open FIFO by O_WRONLY fail");
        }
        return -4;
    }

    wire.value = (int32_t)fifo->value;
    wire.flag = (int64_t)fifo->flag;
    if (write_all(fio, &wire, sizeof(wire)) < 0) {
        perror("write FIFO fail, read first");
        close(fio);
        return -5;
    }
    close(fio);
    return 0;
}

static inline struct PipeFifo read_fifo(long long flag)
{
    struct PipeFifo fifo = { .value = -1, .flag = -1, .reserve = NULL };
    struct PipeFifoWire wire;
    struct stat status;
    int fio;

    if (flag == -1)
        return fifo;
    if (lstat(FIFO_FILE, &status) < 0) {
        perror("lstat fifo fail");
        return fifo;
    }
    if (!S_ISFIFO(status.st_mode)) {
        fprintf(stderr, "'%s' is not a fifo.\n", FIFO_FILE);
        return fifo;
    }
    fio = open(FIFO_FILE, O_RDWR | O_NOFOLLOW);
    if (fio < 0) {
        perror("open FIFO fail");
        return fifo;
    }

    for (;;) {
        char* p = (char*)&wire;
        size_t left = sizeof(wire);
        while (left > 0) {
            ssize_t len = read(fio, p, left); /*Flawfinder: ignore*/
            if (len < 0) {
                if (errno == EINTR)
                    continue;
                if (errno == EAGAIN)
                    break;
                perror("read FIFO fail");
                close(fio);
                return fifo;
            }
            if (len == 0)
                break;
            p += len;
            left -= (size_t)len;
        }
        if (left != 0)
            break;
        fifo.value = (int)wire.value;
        fifo.flag = (long long)wire.flag;
        fifo.reserve = NULL;
        if (fifo.flag == flag)
            break;
        fprintf(stdout, "FIFO catch: { %d, %lld, %p }.\n", fifo.value, fifo.flag, fifo.reserve);
        fifo.flag = -1;
    }
    close(fio);
    return fifo;
}

static inline int pipe_fifo_test(long long flag, int value)
{
    const char* hint = "Usage:\n ./pipefifo [flag] [val (if flag is 0,2)]\n flags:\n -- pipe: 0\n -- fifo: 1(r)/2(w)";
    if (flag < 0) {
        printf("%s\n", hint);
        return -1;
    }
    struct PipeFifo pp0ff = {
        .value = value,
        .flag = flag,
        .reserve = NULL
    };
    int res = -1;
    if (flag == 0) {
        if (open_pipe() < 0)
            return -1;
        pid_t pid = fork();
        if (pid == 0) {
            res = write_pipe(&pp0ff);
            printf("PIPE wrote: { %d, %lld, %p }, stat = %d.\n", pp0ff.value, pp0ff.flag, pp0ff.reserve, res);
            close(filedes[0]);
            close(filedes[1]);
            exit(0);
        } else if (pid > 0) {
            close(filedes[1]);
            pp0ff = read_pipe(&pp0ff);
            printf("PIPE reads: { %d, %lld, %p }\n", pp0ff.value, pp0ff.flag, pp0ff.reserve);
            close(filedes[0]);
        } else {
            perror("fork child fail");
        }
    } else {
        if (flag == 1) {
            pp0ff = read_fifo(FIFO_MSG_FLAG);
            res = (pp0ff.flag == FIFO_MSG_FLAG) ? 0 : -1;
            printf("FIFO reads: { %d, %lld, %p }, stat = %d.\n",
                pp0ff.value, pp0ff.flag, pp0ff.reserve, res);
        } else if (flag == 2) {
            pp0ff.flag = FIFO_MSG_FLAG;
            res = write_fifo(&pp0ff);
            printf("FIFO wrote: { %d, %lld, %p }, stat = %d.\n",
                pp0ff.value, pp0ff.flag, pp0ff.reserve, res);
        } else {
            printf("stat=%d, %s.\n", res, hint);
        }
    }
    return 0;
}

#endif // LINXSRVC_HDWARE_PIPEFIFO_H
