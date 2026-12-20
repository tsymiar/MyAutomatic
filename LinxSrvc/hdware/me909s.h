#pragma once
#include <unistd.h>
#include <getopt.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <termios.h>
#include <time.h>

#define ME909S_WAIT_MS 10000
#define MAX_BUF_LEN 1024
static const char* const PortName = "/dev/ttyUSB0";

static const char ME909Arguments[11][49] = {
    "ATZ",
    "AT+CPIN?",
    "AT+COPS?",
    "AT^SYSCFGEX=\"03\",3fffffff,1,2,7fffffffffffffff,,",
    "AT^SYSINFOEX",
    "AT+CGDCONT=16,\"IP\",\"APN\"",
    "AT^AUTHDATA = 16,,,\"usr\",\"card\"",
    "AT^NDISDUP=1,1,\"cmnet\"",
    "AT+CGACT=1,1",
    "AT+CEREG?",
    "ATDT*99***1#"
};

enum MemUsbCheckResult {
    ME909S_FOUND = 0,
    ME909S_ERROR = -1,
    ME909S_NOT_FOUND = -2
};

static inline int start_pppd()
{
    return 0;
}

static inline int mem_usb_check()
{
    FILE* fusb = fopen("/sys/kernel/debug/usb/devices", "r");
    if (fusb == NULL) {
        perror("WARN: open usb devices file fail");
        return ME909S_ERROR;
    }
    size_t maxlinesize = 256;
    char* strperline = (char*)malloc(maxlinesize);
    if (strperline == NULL) {
        perror("Memory allocation failed");
        fclose(fusb);
        return ME909S_ERROR;
    }
    while (!feof(fusb) && fgets(strperline, maxlinesize - 1, fusb) != NULL) {
        size_t line_len = strnlen(strperline, maxlinesize);
        if (line_len > 0 && strperline[line_len - 1] == '\n') {
            if (strperline[0] == 'P') {
                char* vendor = strstr(strperline, "Vendor=");
                char* prodid = strstr(strperline, "ProdID=");
                if (vendor && prodid
                    && vendor + 7 + 4 <= strperline + line_len
                    && prodid + 7 + 4 <= strperline + line_len
                    && memcmp("12d1", vendor + 7, 4) == 0
                    && memcmp("15c1", prodid + 7, 4) == 0) {
                    free(strperline);
                    fclose(fusb);
                    return ME909S_FOUND;
                }
            }
        }
    }
    free(strperline);
    fclose(fusb);
    return ME909S_NOT_FOUND;
}

static inline int me909s_write_all(int fd, const char* buf, size_t len)
{
    size_t left = len;
    const char* p = buf;
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            perror("serial write fail");
            return -1;
        }
        if (n == 0)
            return -1;
        p += n;
        left -= (size_t)n;
    }
    return 0;
}

static inline int me909s_send_command(int fd, const char* text, char* buff, size_t size)
{
    int len = snprintf(buff, size, "%s\r\n", text);
    if (len < 0 || (size_t)len >= size)
        return -1;
    return me909s_write_all(fd, buff, (size_t)len);
}

static inline int meat_main(void)
{
    fd_set rdfds;
    struct timeval tv;
    char buff[256], rply[MAX_BUF_LEN];
    struct termios options;
    int me_fd;
    int tries = 0;
    int cmds = 0;
    int curr = 0;
    int check = mem_usb_check();

    if (check == ME909S_ERROR) {
        printf("Fail to check me909s device!\n");
        return -1;
    }
    if (check == ME909S_NOT_FOUND)
        printf("WARN: me909s device Not found, continuing anyway.\n");

    me_fd = open(PortName, O_RDWR | O_NOCTTY);
    if (me_fd == -1) {
        fprintf(stderr, "Can't open %s: %s\n", PortName, strerror(errno));
        return -1;
    } else {
        fcntl(me_fd, F_SETFL, 0);
    }

    memset(&options, 0, sizeof(options));
    if (tcgetattr(me_fd, &options) < 0) {
        perror("tcgetattr");
        close(me_fd);
        return -1;
    }
    options.c_cflag |= (CLOCAL | CREAD);
    cfsetispeed(&options, B115200);
    cfsetospeed(&options, B115200);
    options.c_cflag &= ~CSIZE;
    options.c_cflag &= ~CRTSCTS;
    options.c_cflag |= CS8;
    options.c_cflag &= ~CSTOPB;
    options.c_iflag |= IGNPAR;
    tcflush(me_fd, TCIFLUSH);

    options.c_oflag = 0;
    options.c_lflag = 0;

    tcflush(me_fd, TCIOFLUSH);
    if (tcsetattr(me_fd, TCSANOW, &options) == 0) {
        printf("Serial of %s being ready...\n", PortName);
    }

    for (;;) {
        FD_ZERO(&rdfds);
        FD_SET(me_fd, &rdfds);
        tv.tv_sec = 1;
        tv.tv_usec = 500000;

        int ret = select(me_fd + 1, &rdfds, NULL, NULL, &tv);
        if (ret < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            break;
        }
        if (ret == 0 || !FD_ISSET(me_fd, &rdfds)) {
            tries++;
            if (tries == 1 && cmds == 0) {
                me909s_send_command(me_fd, ME909Arguments[0], buff, sizeof(buff));
                struct timespec nap = { 0, ME909S_WAIT_MS * 1000 };
                nanosleep(&nap, NULL);
            } else if (tries > 1000) {
                printf("Cause too many timeout, listing AT commands and exiting loop.\n");
                for (curr = 0; curr < 11; curr++) {
                    printf("\t%s\n", ME909Arguments[curr]);
                }
                break;
            }
            continue;
        }

        ssize_t rd_stdin;
        memset(rply, 0, sizeof(rply));
        if ((rd_stdin = read(me_fd, rply, sizeof(rply) - 1)) > 0) { /*Flawfinder: ignore*/
            rply[rd_stdin] = '\0'; // Null-terminate the buffer
            if (strstr(rply, ">")) {
                printf("Enter text to serial: ");
                memset(buff, 0, sizeof(buff));
                if (scanf("%140s", buff) == 1)
                    me909s_write_all(me_fd, buff, strnlen(buff, sizeof(buff)));
                continue;
            }
            if (strstr(rply, "OK") == NULL)
                continue;
            if (cmds == 0)
                printf("First command '%s' reply:\n--------\n%s\n--------\n", ME909Arguments[0], rply);
            else
                printf("Reply from %s:\n--------\n%s\n--------\n", PortName, rply);
            cmds++;
        }
        if (strstr(rply, "CONNECT")) {
            printf("--> CONNECT received; start_pppd does nothing in this stub.\n");
            start_pppd();
            break;
        }
        struct timespec wait_time = { 0 };
        wait_time.tv_nsec = ME909S_WAIT_MS * 1000;
        nanosleep(&wait_time, NULL);

        memset(buff, 0, sizeof(buff));
        if (cmds <= 10 && curr == 0) {
            printf("Current AT Command %d: %s\n", cmds, ME909Arguments[cmds]);
            me909s_send_command(me_fd, ME909Arguments[cmds], buff, sizeof(buff));
        } else {
            printf("New serial command('q' to quit): ");
            if (scanf("%64s", rply) != 1) {
                printf("Read serial command(limit 1~64) fail, exiting.\n");
                break;
            }
            if (memcmp("q", rply, 2) == 0)
                break;
            me909s_send_command(me_fd, rply, buff, sizeof(buff));
        }
        tries = 0;
    }
    close(me_fd);
    return tries;
}
