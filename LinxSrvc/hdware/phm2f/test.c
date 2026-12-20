#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <stdint.h>
#include <limits.h>

#define DEVICE_NAME "/dev/phy_mem_drv"
#define IOCTL_MAGIC 0x12347379
#define MAX_FILES 256

#define IOCTL_SET_PHY_ADDR   _IOW(IOCTL_MAGIC, 1, struct phy_addr_params)
#define IOCTL_ADD_USER_FD    _IOW(IOCTL_MAGIC, 2, int)
#define IOCTL_WRITE_CHUNK    _IOW(IOCTL_MAGIC, 3, struct chunk_params)
#define IOCTL_CLOSE_FILE     _IOW(IOCTL_MAGIC, 4, int)
#define IOCTL_SYNC_FILE      _IOW(IOCTL_MAGIC, 5, int)
#define CHUNK_SIZE (1024 * 1024)

typedef uint64_t phys_addr_t;

struct phy_addr_params {
    phys_addr_t phys_addr;
    unsigned long total_size;
};

struct chunk_params {
    int usr_id;
    size_t mem_offset;
    size_t chunk_size;
    size_t file_offset;
};

static unsigned long getUsecTime()
{
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0)
        return 0;
    return (unsigned long)(tv.tv_sec * 1000000ULL + tv.tv_usec);
}

int main(int argc, char* argv[])
{
    struct phy_addr_params phy_params;
    int* fids = NULL;
    int dev_fd = -1;
    int maxfiles = 1;
    unsigned long start, elapsed;

    if (argc < 3) {
        fprintf(stderr, "Usage: %s <hex phys_addr> <hex total_size> [hex chunk_size] [max files]\n", argv[0]);
        return -1;
    }

    phy_params.phys_addr = strtoul(argv[1], NULL, 16);
    phy_params.total_size = strtoul(argv[2], NULL, 16);
    if (phy_params.phys_addr == 0 || phy_params.total_size == 0) {
        fprintf(stderr, "Invalid physical address or total size: %lu, %lu.\n",
            phy_params.phys_addr, phy_params.total_size);
        return -1;
    }

    unsigned long chunk_size = CHUNK_SIZE;
    if (argc > 3) {
        chunk_size = strtoul(argv[3], NULL, 16);
        if (chunk_size == 0 || chunk_size > phy_params.total_size) {
            fprintf(stderr, "Invalid chunk size: %lu.\n", chunk_size);
            return -1;
        }
    }
    if (argc > 4) {
        char* tail = NULL;
        long parsed = strtol(argv[4], &tail, 10);
        if (*tail != '\0' || parsed < 1 || parsed > MAX_FILES) {
            fprintf(stderr, "Invalid file count: %s.\n", argv[4]);
            return -1;
        }
        maxfiles = (int)parsed;
    }

    fids = calloc((size_t)maxfiles, sizeof(*fids));
    if (fids == NULL) {
        perror("Failed to allocate file descriptor array");
        return -1;
    }

    dev_fd = open(DEVICE_NAME, O_RDWR);
    if (dev_fd < 0) {
        perror("Failed to open device node "DEVICE_NAME);
        free(fids);
        return -1;
    }

    if (ioctl(dev_fd, IOCTL_SET_PHY_ADDR, &phy_params) < 0) {
        perror("Failed to set physical address");
        close(dev_fd);
        free(fids);
        return -1;
    }

    for (int i = 0; i < maxfiles; i++) {
        char filename[128];
        int added_fd;
        snprintf(filename, sizeof(filename), "file%d.bin", i);
        int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            perror("Failed to open output file");
            close(dev_fd);
            free(fids);
            return -1;
        }
        added_fd = fd;
        if (ioctl(dev_fd, IOCTL_ADD_USER_FD, &added_fd) < 0) {
            perror("Failed to register file descriptor");
            close(fd);
            close(dev_fd);
            free(fids);
            return -1;
        }
        fids[i] = added_fd;
        close(fd);
    }

    int write_failed = 0;
    start = getUsecTime();
    for (int i = 0; i < maxfiles; i++) {
        for (size_t offset = 0; offset < phy_params.total_size; offset += chunk_size) {
            struct chunk_params chunk_params = { 0 };
            chunk_params.usr_id = fids[i];
            chunk_params.mem_offset = offset;
            chunk_params.file_offset = offset;
            chunk_params.chunk_size = (phy_params.total_size - offset) < chunk_size ?
                (phy_params.total_size - offset) : chunk_size;
            if (ioctl(dev_fd, IOCTL_WRITE_CHUNK, &chunk_params) < 0) {
                perror("Failed to write chunk");
                write_failed = 1;
                break;
            }
        }
    }
    elapsed = getUsecTime() - start;
    unsigned long long total_written =
        (unsigned long long)phy_params.total_size * (unsigned long long)maxfiles;
    if (write_failed) {
        printf("Write interrupted: some chunks failed.\n");
    } else if (elapsed == 0) {
        printf("%llu bytes written, speed N/A.\n", total_written);
    } else {
        printf("%llu bytes written, speed %.3f MiB/s.\n",
            total_written,
            ((double)total_written / (1024.0 * 1024.0)) / ((double)elapsed / 1000000.0));
    }

    for (int i = 0; i < maxfiles; i++) {
        if (ioctl(dev_fd, IOCTL_SYNC_FILE, &fids[i]) < 0) {
            perror("Failed to sync file");
            close(dev_fd);
            free(fids);
            return -1;
        }
        if (ioctl(dev_fd, IOCTL_CLOSE_FILE, &fids[i]) < 0) {
            perror("Failed to close file");
            close(dev_fd);
            free(fids);
            return -1;
        }
    }
    close(dev_fd);
    free(fids);
    return 0;
}
