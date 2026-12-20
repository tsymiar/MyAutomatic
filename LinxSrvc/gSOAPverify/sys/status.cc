#include "status.h"

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/host_info.h>
#include <mach/vm_statistics.h>
#endif

// 可用物理页数: Linux 用 sysconf(_SC_AVPHYS_PAGES);
// macOS 未定义该宏, 改用 Mach host_statistics64 统计 空闲 + 非活跃 + 投机 页
static long available_pages(void)
{
#if defined(__APPLE__)
    vm_statistics64_data_t vmstat;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
        (host_info_t)&vmstat, &count) == KERN_SUCCESS) {
        return (long)vmstat.free_count
            + (long)vmstat.inactive_count
            + (long)vmstat.speculative_count;
    }
    return 0;
#elif defined(_SC_AVPHYS_PAGES)
    return sysconf(_SC_AVPHYS_PAGES);
#else
    return sysconf(_SC_PHYS_PAGES);
#endif
}

int get_mem_stat(const char* ip, st_sys* sys)
{
    if (ip == nullptr || sys == nullptr) {
        return -1;
    }
    // ---------- 主机名/IP 解析 ----------
    struct in_addr addr;
    int rtn = 0;
    if (inet_aton(ip, &addr) != 0) {
        // getnameinfo 替代已弃用的 gethostbyaddr
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_addr = addr;
        // 与 sys->s_host 同长，getnameinfo 结果不会超出目标缓冲
        char hostname[SYS_HOST_LEN] = { 0 };
        rtn = getnameinfo(reinterpret_cast<const struct sockaddr*>(&sa), sizeof(sa),
            hostname, sizeof(hostname), NULL, 0, 0);
        if (rtn == 0) {
            // 定长数组 + snprintf，调用方无需 free
            snprintf(sys->s_host, sizeof(sys->s_host), "%s", hostname);
        }
    } else {
        // getaddrinfo 替代已弃用的 gethostbyname
        struct addrinfo hints, * result = nullptr;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        rtn = getaddrinfo(ip, NULL, &hints, &result);
        if (rtn == 0 && result != nullptr) {
            struct sockaddr_in* sa = (struct sockaddr_in*)result->ai_addr;
            addr.s_addr = sa->sin_addr.s_addr;
            snprintf(sys->s_host, sizeof(sys->s_host), "%s", ip);  // 原始 IP 作为主机名
            snprintf(sys->ss_addr, sizeof(sys->ss_addr), "%s", inet_ntoa(addr));
            freeaddrinfo(result);
        }
    }
    printf("address: %s\n", sys->ss_addr[0] != '\0' ? sys->ss_addr : "unknown");
    // ---------- 内存统计 ----------
    sys->li_cpu = sysconf(_SC_NPROCESSORS_CONF);
    long page_size = sysconf(_SC_PAGESIZE);
    sys->li_page = page_size / 1024;
    long num_pages = sysconf(_SC_PHYS_PAGES);       // 总物理页数
    long free_pages = available_pages();            // 可用物理页数 (macOS 无 _SC_AVPHYS_PAGES)

    long long mem = (long long)num_pages * (long long)page_size;
    sys->mem_all = mem / ONE_MB;
    long long free_mem = (long long)free_pages * (long long)page_size;
    sys->mem_free = free_mem / ONE_MB;

    printf("CPU: %ld core(s)\n"
        "memory pages: %ldK\n"
        "total RAM: %lldMB\n"
        "FREE RAM: %lldMB (%.3f%%)\n",
        sys->li_cpu, sys->li_page, sys->mem_all, sys->mem_free,
        sys->mem_all > 0 ? (100.f * sys->mem_free / sys->mem_all) : 0.f);
    return 0;
}

int detect_eth_cable(const char* ifname)
{
    if (ifname == nullptr) {
        return -1;
    }

    // 接口名超长要提前拒绝：ifr_name 只有 IFNAMSIZ 字节且需留 '\0'
    // 用 strnlen 而不是 strlen：不会越过 IFNAMSIZ 去读没有 '\0' 的入参
    if (strnlen(ifname, IFNAMSIZ) >= IFNAMSIZ) {
        fprintf(stderr, "Interface name too long: %s\n", ifname);
        return -1;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("Cannot get control socket");
        return -1;
    }

    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    // snprintf 已按 IFNAMSIZ 截断，不要尝试改写入参（ifname 是 const）
    snprintf(ifr.ifr_name, IFNAMSIZ, "%s", ifname);
    struct sys_ethtool_value ethval;
    memset(&ethval, 0, sizeof(ethval));
    ethval.cmd = ETHTOOL_GLINK_VAL;
    ifr.ifr_data = reinterpret_cast<char*>(&ethval);

    if (ioctl(fd, SIOCETHTOOL_CMD, &ifr) == 0) {
        fprintf(stdout, "Link detecting %s\n", ethval.data ? "OK" : "fail");
        close(fd);
        return (ethval.data == 1 ? 1 : 0);
    }
    if (errno != EOPNOTSUPP) {
        perror("Cannot get link status");
    }
    close(fd);
    return -1;
}
