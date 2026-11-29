#ifdef GPIO
#include "gpio.h"
#elif defined(ME9S)
#include "me909s.h"
#elif defined(PIPE_FIFO)
#include <stdlib.h>
#include "pipefifo.h"
#elif defined(VIDEO) || defined(SNAP)
#include "test.h"
#elif defined(DRIVER)
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#else
#error compile command unsupported
#endif

int main(int argc, char** argv)
{
    (void)argc;
    (void)argv;
#ifdef GPIO
    if (argc > 3) {
        set_gpio_by_direction(atoi(argv[1]), atoi(argv[2]), atoi(argv[3]));
    } else if (argc == 3) {
        set_gpio_export(atoi(argv[1]), atoi(argv[2]));
    } else if (argc == 2) {
        gpio_hint(get_gpio_value(atoi(argv[1])));
    } else {
        gpio_hint(-1);
    }
#elif defined(ME9S)
    meat_main();
#elif defined(PIPE_FIFO)
    if (argc >= 2) {
        pipe_fifo_test((long long)atoi(argv[1]), argv[2] == NULL ? -1 : atoi(argv[2]));
    } else {
        pipe_fifo_test(-1, 0);
    }
#elif defined(VIDEO)
    video_capture(argc, argv);
#elif defined(SNAP)
    snap_image_test("image", 640, 480);
#elif defined(DRIVER)
#define DEV_NODE "/dev/chars-node"
#define SizeOfBuf 1024
    int fd = open(DEV_NODE, O_RDWR, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        perror("open [" DEV_NODE "] fail");
        return -1;
    } else {
        char msg[SizeOfBuf];
        ssize_t len = read(fd, msg, sizeof(msg) - 1); /*Flawfinder: ignore*/
        if (len < 0) {
            perror("read fail");
            close(fd);
            return -1;
        }
        msg[len > 0 ? len : 0] = '\0';
        printf("Default chars is [%s].\n", msg);
        printf("Please input a string written to chars device: ");
        if (scanf("%1023s", msg) != 1) {
            fprintf(stderr, "scanf error\n");
            close(fd);
            return -1;
        }
        size_t left = strnlen(msg, sizeof(msg));
        char* out = msg;
        while (left > 0) {
            ssize_t wlen = write(fd, out, left);
            if (wlen < 0) {
                if (errno == EINTR)
                    continue;
                perror("write fail");
                close(fd);
                return -1;
            }
            if (wlen == 0)
                break;
            out += wlen;
            left -= (size_t)wlen;
        }
        ssize_t rlen = read(fd, msg, sizeof(msg) - 1); /*Flawfinder: ignore*/
        if (rlen < 0) {
            perror("read fail");
            close(fd);
            return -1;
        }
        msg[rlen > 0 ? rlen : 0] = '\0';
        printf("Chars [%s] written to '%s'.\n", msg, DEV_NODE);
        close(fd);
    }
#endif
    return 0;
}
