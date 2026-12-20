#pragma once
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>

#define GPIO_FILES "/sys/class/gpio/"

enum GpioValue {
    LOW = 0,
    HIGH
};

struct GpioChip {
    unsigned int gpio;
    const char* name;
};

static const struct GpioChip chips[] = {
[0] = {
.gpio = 57,
.name = "CAM1_GPIO"
},
};

static inline int gpio_is_valid(unsigned int gpio)
{
    char file[64];
    snprintf(file, sizeof(file), "%sgpio%u", GPIO_FILES, gpio);
    return access(file, F_OK) == 0;
}

static inline int gpio_request(unsigned int gpio, const char* label)
{
    char value[64];
    snprintf(value, sizeof(value), GPIO_FILES "gpio%u/value", gpio);
    int file = open(value, O_RDONLY | O_NONBLOCK);
    if (file < 0) {
        perror(label);
    }
    return file;
}

static inline void gpio_free(int file)
{
    close(file);
}

static inline int write_all(int file, const char* value, size_t len)
{
    size_t left = len;
    const char* p = value;
    while (left > 0) {
        ssize_t n = write(file, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            perror("write GPIO fail");
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        p += n;
        left -= (size_t)n;
    }
    return 0;
}

static inline int set_gpio_export(unsigned int gpio, int direction_may_change)
{
    const char* operate = direction_may_change ? "export" : "unexport";
    fprintf(stdout, "%sing GPIO %u.\n", operate, gpio);

    char node[64];
    snprintf(node, sizeof(node), GPIO_FILES "%s", operate);
    int file = open(node, O_WRONLY);
    if (file < 0) {
        perror(__FUNCTION__);
        return file;
    }

    char pin[16];
    int len = snprintf(pin, sizeof(pin), "%u", gpio);
    int ret = write_all(file, pin, (size_t)len);
    close(file);

    return ret;
}

static inline int set_gpio_direct(unsigned int gpio, int direct)
{
    char dir[64];
    snprintf(dir, sizeof(dir), "%sgpio%u/direction", GPIO_FILES, gpio);
    int file = open(dir, O_WRONLY);
    if (file < 0) {
        perror(__FUNCTION__);
        return file;
    }

    int ret = write_all(file, direct ? "out" : "in", direct ? 3 : 2);
    close(file);

    return ret;
}

static inline int set_gpio_value(unsigned int gpio, int value)
{
    char val[64];
    snprintf(val, sizeof(val), GPIO_FILES "gpio%u/value", gpio);
    int file = open(val, O_WRONLY);
    if (file < 0) {
        perror("set_gpio_value");
        return file;
    }

    const char* ch = (value == LOW ? "0" : "1");
    int ret = write_all(file, ch, 1);
    close(file);

    return ret;
}

static inline int get_gpio_value(unsigned int gpio)
{
    char val[64];
    snprintf(val, sizeof(val), GPIO_FILES "gpio%u/value", gpio);
    int file = open(val, O_RDONLY);
    if (file < 0) {
        perror(__FUNCTION__);
        return -1;
    }

    char ch;
    ssize_t len = read(file, &ch, 1); /*Flawfinder: ignore*/
    if (len < 0) {
        perror("get_gpio_value");
        close(file);
        return -1;
    }
    close(file);

    if (len != 1) {
        return -2;
    }

    return (ch == '0' ? 0 : 1);
}

static inline int set_gpio_by_direction(unsigned int gpio, int value, int direct)
{
    fprintf(stdout, "setting GPIO %u value to %s as %s pin.\n", gpio, value == LOW ? "LOW" : "HIGH", direct == 0 ? "in" : "out");
    if (set_gpio_direct(gpio, direct) != 0) {
        fprintf(stderr, "set GPIO %u direction fail\n", gpio);
        return -1;
    }
    return set_gpio_value(gpio, value);
}

static inline void gpio_hint(int val)
{
    if (val >= 0) {
        printf("GPIO status [%d]\n", val);
    } else {
        fprintf(stdout, "Usage:\n./chigpio [id] [value/(un)export] [direct]."
            "\n++ put 1 parameter to get, 2 to export, 3 to set."
            "\n-- id: \tset/get/export GPIO pin index"
            "\n-- value: \tvalue set to the pin, LOW=0/HIGH=1"
            "\n-- export: \texport(1) a pin or not(0)"
            "\n-- direct: \tset GPIO direction as in-0/out-1\n");
    }
}
