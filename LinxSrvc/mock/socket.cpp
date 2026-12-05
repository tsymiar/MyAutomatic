#include <iostream>
#include <iomanip>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <csignal>
#include <ctime>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <queue>
#include <mutex>
#include <thread>
#include <vector>
#include <atomic>

using namespace std;

const int MAX_PKG_SIZE = 0x400000;      // Max bytes per packet / single read: 4M
const int MAX_WORK_THREADS = 64;        // Upper bound on sender worker threads
const int MAX_QUEUE_SIZE = 1000;        // Send queue capacity

enum TCPUDP {
    TCP = 1,
    UDP = 0,
    MCAST = 2
};

struct RuntimeState {
    atomic<float> fBps{ 0 };
    atomic<float> progress{ 0 };
    volatile sig_atomic_t bserv = 0;
    volatile sig_atomic_t running = 1;
    volatile sig_atomic_t dealFile = 0;
    TCPUDP how = TCP;
    FILE* filep = NULL;
    volatile sig_atomic_t fileno = -1;
    volatile sig_atomic_t sock = -1;
    int port = 8899;
} g_state;

// Owns its own copy of the payload, freed after send; caller's buffer is never borrowed
struct Message {
    char* addr;
    int size;
    int sock;

    Message() : addr(nullptr), size(0), sock(-1) {}
    Message(const Message&) = delete;
    Message& operator=(const Message&) = delete;
    Message(Message&& other) noexcept : addr(other.addr), size(other.size), sock(other.sock)
    {
        other.addr = nullptr;
        other.size = 0;
    }
    Message& operator=(Message&& other) noexcept
    {
        if (this != &other) {
            release();
            addr = other.addr;
            size = other.size;
            sock = other.sock;
            other.addr = nullptr;
            other.size = 0;
        }
        return *this;
    }
    ~Message()
    {
        release();
    }

    void release()
    {
        if (addr != nullptr) {
            free(addr);
            addr = nullptr;
        }
        size = 0;
    }

    bool assign(const void* data, size_t len, int fd)
    {
        release();
        addr = static_cast<char*>(malloc(len > 0 ? len : 1));
        if (addr == nullptr) {
            return false;
        }
        if (len > 0) memcpy(addr, data, len);
        size = static_cast<int>(len);
        sock = fd;
        return true;
    }
};

mutex g_mutex{ };
queue<Message> g_msgQue{ };
atomic<bool> g_sentOver(false);         // Set once the sender finishes queuing; workers exit on this

uint64_t getUsecTime()
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return static_cast<uint64_t>(tv.tv_sec) * 1000000ULL + static_cast<uint64_t>(tv.tv_usec);
}

// Refresh the throughput roughly once per second
void tickRate(uint64_t& stamp, uint64_t& bytes)
{
    uint64_t now = getUsecTime();
    if (now - stamp > 1000000ULL) {
        g_state.fBps = static_cast<float>(bytes) / static_cast<float>(now - stamp) * 1000000.f;
        stamp = now;
        bytes = 0;
    }
}

void queuePush(Message&& msg)
{
    lock_guard<mutex> guard(g_mutex);
    g_msgQue.push(std::move(msg));
}

int queuePop(Message& msg)
{
    lock_guard<mutex> guard(g_mutex);
    if (g_msgQue.empty()) {
        return -1;
    }
    msg = std::move(g_msgQue.front());
    g_msgQue.pop();
    return 0;
}

size_t queueSize()
{
    lock_guard<mutex> guard(g_mutex);
    return g_msgQue.size();
}

void wait(unsigned int tms)
{
    struct timespec ts;
    ts.tv_sec = tms / 1000;
    ts.tv_nsec = static_cast<long>(tms % 1000) * 1000000L;   // Split into sec + nsec to avoid tv_nsec overflow
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
}

// TCP sends may be partial; retry until everything is queued or a real error occurs.
bool sendAll(int fd, const char* data, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, data + sent, len - sent, 0);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

static void closeRecvFile()
{
    if (g_state.filep != NULL) {
        fclose(g_state.filep);
        g_state.filep = NULL;
    }
}

// Async-signal-safe: flip the flag and close the fd only; stdio and exit stay
// on the main flow. The interactive client blocks on stdin, which cannot be
// woken by a flag, so it hard-exits here; a second Ctrl-C forces any stuck path.
void signal_stop(int)
{
    static volatile sig_atomic_t busy = 0;
    if (busy) {
        _exit(130);
    }
    busy = 1;
    g_state.running = 0;
    if (g_state.sock != -1) {
        close(g_state.sock);                    // wakes accept/recv/send blocked on this fd
        g_state.sock = -1;
    }
    if (!g_state.bserv && !g_state.dealFile) {
        _exit(0);
    }
}

// Main-thread cleanup: flush and close what the signal handler must not touch.
void cleanupState()
{
    closeRecvFile();
    if (g_state.sock != -1) {
        close(g_state.sock);
        g_state.sock = -1;
    }
}

static bool is_multicast_addr(const char* ip)
{
    in_addr_t a = inet_addr(ip);
    if (a == INADDR_NONE) return false;
    uint32_t h = ntohl(a);
    return (h >= 0xE0000000 && h <= 0xEFFFFFFF); // Multicast range: 224.0.0.0 - 239.255.255.255
}

int server(int argc, char* argv[])
{
    const char* file = "./test.dat";
    const char* mgroup = NULL;
    g_state.bserv = true;
    if (argc < 2) {
        cout << "Usage: " << argv[0] << " <listen port> [TCP(1)/UDP(0)/MCAST(2)] [pkgsize] [save filename(0 if no save)] [mcast_group]" << endl;
        return -1;
    }
    g_state.port = atoi(argv[1]);
    if (g_state.port <= 0 || g_state.port > 65535) {
        fprintf(stderr, "invalid port: %s\n", argv[1]);
        return -1;
    }
    if (argc > 2) {
        int how = atoi(argv[2]);
        if (how != TCP && how != UDP && how != MCAST) {
            fprintf(stderr, "Error protocol: %s (0=UDP,1=TCP,2=MCAST)\n", argv[2]);
            return -1;
        }
        g_state.how = static_cast<TCPUDP>(how);
    } else {
        g_state.how = TCP;
    }
    int pkgsize = 1024;
    if (argc > 3) {
        pkgsize = atoi(argv[3]);
        if (pkgsize > MAX_PKG_SIZE) {
            pkgsize = MAX_PKG_SIZE;
            cout << "message size too big, fixed to 4M." << endl;
        }
        if (pkgsize <= 0) {
            pkgsize = 1024;                     // Negative value would yield a huge size_t; clamp it
            cout << "message size invalid, fixed to 1024." << endl;
        }
    }
    if (argc > 4) {
        file = argv[4];
        if (file[0] != '0') {
            g_state.dealFile = true;
        }
    }
    if (argc > 5) {
        mgroup = argv[5];
    }
    int ssock = -1;
    if (g_state.how == TCP) {
        if ((ssock = socket(AF_INET, SOCK_STREAM, 0)) == ~0) {
            perror("socket");
            return -4;
        }
    } else {
        ssock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (ssock < 0) {
            perror("socket");
            return -4;
        }
        // Allow multiple listeners to share the port (required for multicast)
        int reuse = 1;
        if (setsockopt(ssock, SOL_SOCKET, SO_REUSEADDR, (const void*)&reuse, sizeof(reuse)) < 0) {
            perror("setsockopt SO_REUSEADDR");
            // Non-fatal
        }
    }
    g_state.sock = ssock;
    cout << "server start by " << (g_state.how == TCP ? "TCP" : (g_state.how == MCAST ? "MCAST" : "UDP"))
        << ", pkgsize:" << pkgsize << (g_state.dealFile ? ", write to '" + string(file) + "'" : "")
        << (mgroup ? (", join multicast '" + string(mgroup) + "'") : "") << " ok." << endl;
    struct sockaddr_in local;
    local.sin_family = AF_INET;
    local.sin_port = htons(static_cast<uint16_t>(g_state.port));
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(ssock, reinterpret_cast<struct sockaddr*>(&local), sizeof(local)) < 0) {
        close(ssock);
        perror("bind");
        return -5;
    }

    // Join the IPv4 multicast group if one was given
    if (g_state.how == MCAST && mgroup != NULL && is_multicast_addr(mgroup)) {
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        mreq.imr_multiaddr.s_addr = inet_addr(mgroup);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        if (setsockopt(ssock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
            perror("setsockopt IP_ADD_MEMBERSHIP");
            // Failure is non-fatal
        } else {
            cout << "joined multicast group " << mgroup << endl;
        }
    }

    cout << "socket bind port " << g_state.port << " ok." << endl;
    if (g_state.how == TCP) {
        if (listen(ssock, 50) < 0) {
            close(ssock);
            perror("listen");
            return -6;
        }
    }
    cout << "socket listen INADDR_ANY(" << ssock << ")." << endl;
    uint64_t start = getUsecTime();
    uint64_t total = 0;
    uint64_t calclen = 0;
    timeval timeout = { 0, 3000 };
    socklen_t locsize = sizeof(local);
    vector<unsigned char> msgbuf(static_cast<size_t>(pkgsize));
    char ip[16];
    fd_set fds;
    FD_ZERO(&fds);
    while (g_state.running) {
        if (g_state.how == TCP) {
            int csock = accept(ssock, reinterpret_cast<struct sockaddr*>(&local), &locsize);
            if (csock < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (g_state.running) {          // real accept error; Ctrl-C closed the fd already
                    perror("accept");
                    return -7;
                }
                break;
            }
            if (g_state.dealFile) {
                if ((g_state.filep = fopen(file, "wb+")) == NULL) {
                    fprintf(stderr, "recv fopen error: %s.\n", strerror(errno));
                    return -1;
                }
            }
            inet_ntop(AF_INET, (void*)&local.sin_addr, ip, 16);
            cout << "socket accept from " << ip << ":" << ntohs(local.sin_port) << ", waiting message..." << endl;
            while (g_state.running) {
                FD_ZERO(&fds);                      // select mutates both fd set and timeout; rebuild each loop
                FD_SET(csock, &fds);
                timeout.tv_sec = 0;
                timeout.tv_usec = 3000;
                int status = select(csock + 1, &fds, NULL, NULL, &timeout);
                if (status < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    perror("select");
                    break;
                }
                if (status == 0 || !FD_ISSET(csock, &fds)) {
                    continue;
                }
                ssize_t rcvlen = ::recv(csock, reinterpret_cast<char*>(msgbuf.data()), static_cast<size_t>(pkgsize), 0);
                if (rcvlen > 0) {
                    calclen += static_cast<uint64_t>(rcvlen);
                    total += static_cast<uint64_t>(rcvlen);
                    tickRate(start, calclen);
                    if (g_state.dealFile && g_state.filep != NULL) {
                        size_t i_write_count = fwrite(msgbuf.data(), 1, static_cast<size_t>(rcvlen), g_state.filep);
                        if (i_write_count != static_cast<size_t>(rcvlen)) {
                            fprintf(stderr, "recv data write failed: %s, write(count=%zu,size=%zd).\n", strerror(errno), i_write_count, rcvlen);
                            closeRecvFile();
                        } else if (rcvlen < 0x10000) {
                            fsync(fileno(g_state.filep));   // Flush small packets promptly
                        }
                    }
                } else if (rcvlen == 0) {
                    sync();
                    cout << "\nrcvd total size: " << total << endl;
                    close(csock);
                    cout << "lose connection(" << csock << ")" << endl;
                    total = 0;
                    break;
                } else {
                    close(csock);
                    perror("recv");
                    break;
                }
            }
            closeRecvFile();
        } else {
            FD_ZERO(&fds);
            FD_SET(ssock, &fds);
            timeout.tv_sec = 0;
            timeout.tv_usec = 3000;
            int status = select(ssock + 1, &fds, NULL, NULL, &timeout);
            if (status < 0) {
                if (errno == EINTR) continue;
                perror("select");
                break;
            }
            if (status > 0) {
                if (FD_ISSET(ssock, &fds)) {
                    ssize_t rcvlen = 0;
                    struct sockaddr_in loc;
                    socklen_t loclen = sizeof(loc);
                    if ((rcvlen = ::recvfrom(ssock, reinterpret_cast<char*>(msgbuf.data()), static_cast<size_t>(pkgsize), 0, reinterpret_cast<struct sockaddr*>(&loc), &loclen)) < 0) {
                        continue;
                    }
                    calclen += static_cast<uint64_t>(rcvlen);
                    tickRate(start, calclen);
                    inet_ntop(AF_INET, (void*)&loc.sin_addr, ip, sizeof(ip));
                    printf("recv from %s:%d size=%zd\n", ip, ntohs(loc.sin_port), rcvlen);
                    // Batch-print 32 hex bytes per line
                    for (ssize_t i = 0; i < rcvlen; ) {
                        char line[3 * 32 + 1] = "";
                        char* p = line;
                        ssize_t end = i + 32 < rcvlen ? i + 32 : rcvlen;
                        for (; i < end; ++i) {
                            p += snprintf(p, sizeof(line) - static_cast<size_t>(p - line),
                                          "%02x ", msgbuf[static_cast<size_t>(i)]);
                        }
                        printf("%s\n", line);
                    }
                    if (rcvlen == 0) {
                        printf("\n");
                    }
                    printf("recv[%d] size %zd ok.\n", ssock, rcvlen);
                }
            }
        }
    }
    cleanupState();
    cout << "server exit." << endl;
    return 0;
}

void usage(const char* prog)
{
    cout << "Usage: " << prog << " <IP> <server port> [TCP(1, default)/UDP(0)] [package size(64B, default)] [send filename] [thread count]" << endl;
}

int client(int argc, char* argv[])
{
    int ssock = -1;
    struct sockaddr_in local;
    local.sin_family = AF_INET;
    int caplen = 1024;
    const char* file = "./test";
    size_t thrds = 1;
    g_state.bserv = false;
    vector<char> msgbuf(1024);
    vector<thread> works;                       // joined after the send loop; empty outside file mode
    if (argc <= 2) {
        usage(argv[0]);
        return -1;
    }
    const char* ip = argv[1];
    local.sin_addr.s_addr = inet_addr(ip);
    if (local.sin_addr.s_addr == INADDR_NONE && strcmp(ip, "255.255.255.255") != 0) {
        fprintf(stderr, "invalid ip: %s\n", ip);
        return -1;
    }
    g_state.port = atoi(argv[2]);
    if (g_state.port <= 0 || g_state.port > 65535) {
        fprintf(stderr, "invalid port: %s\n", argv[2]);
        return -1;
    }
    local.sin_port = htons(static_cast<uint16_t>(g_state.port));
    if (argc > 3) {
        int how = atoi(argv[3]);
        if (how != TCP && how != UDP && how != MCAST) {
            fprintf(stderr, "Error protocol: %s (0=UDP,1=TCP,2=MCAST)\n", argv[3]);
            return -1;
        }
        g_state.how = static_cast<TCPUDP>(how);
    }
    if (argc > 4) {
        caplen = atoi(argv[4]);
        if (caplen > MAX_PKG_SIZE) {
            caplen = MAX_PKG_SIZE;
            cout << "message caplen too big, fixed to 4M." << endl;
        }
        if (caplen <= 0) {
            caplen = static_cast<int>(msgbuf.size());
            cout << "message caplen invalid, fixed to " << caplen << "." << endl;
        }
        msgbuf.resize(static_cast<size_t>(caplen));   // Let --package size govern the per-send size
    }
    if (argc > 5) {
        file = argv[5];
        g_state.dealFile = true;
    }
    cout << "client start by " << (g_state.how == TCP ? "TCP" : (g_state.how == MCAST ? "MCAST" : "UDP")) << " send-to " << ip << ":" << g_state.port << " caplen=" << caplen << (g_state.dealFile ? ", file=" + string(file) : "") << " ok." << endl;
    bool is_mcast = is_multicast_addr(ip);
    if (argc > 6) {
        thrds = static_cast<size_t>(atoi(argv[6]));
        if (thrds < 1) {
            thrds = 1;
        }
        if (thrds > MAX_WORK_THREADS) {
            thrds = MAX_WORK_THREADS;
            cout << "thread count too big, fixed to " << MAX_WORK_THREADS << "." << endl;
        }
    }
    if (g_state.how == TCP) {
        ssock = socket(PF_INET, SOCK_STREAM, 0);
        if (ssock == -1) {
            perror("socket");
            return -1;
        }
        int ret = connect(ssock, reinterpret_cast<struct sockaddr*>(&local), sizeof(local));
        if (ret == -1) {
            perror("connect");
            close(ssock);
            return -1;
        }
    } else {
        ssock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (ssock < 0) {
            perror("socket");
            return -1;
        }
        // Multicast: set TTL (loopback left at default)
        if (is_mcast) {
            unsigned char ttl = 32; // Multicast TTL = 32
            if (setsockopt(ssock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) < 0) {
                perror("setsockopt IP_MULTICAST_TTL");
            }
            // loopback left at default (optionally enabled)
        }
    }
    g_state.sock = ssock;                       // the signal handler closes this fd to wake blocked sends
    // Created after connect: an early return before this point must not leave
    // joinable threads behind (vector<thread> would abort in its destructor).
    if (thrds > 1 && g_state.how == TCP && g_state.dealFile) {  // workers only drain the file-send queue
        works.reserve(thrds);
        for (size_t i = 0; i < thrds; i++) {
            works.emplace_back([&, i] {
                Message msg;
                uint64_t total = 0;
                while (!g_sentOver || queueSize() > 0) {   // Exit only after sender done and queue drained
                    if (queuePop(msg) < 0) {
                        wait(1);
                        continue;
                    }
                    if (msg.sock >= 0 && msg.size > 0 && msg.addr != nullptr) {
                        if (!sendAll(msg.sock, msg.addr, static_cast<size_t>(msg.size))) {
                            fprintf(stderr, "send failed, socket=%d, size=%d.\n", msg.sock, msg.size);
                        } else {
                            total += static_cast<uint64_t>(msg.size);
                        }
                    }
                    msg.release();
                }
                cout << "work thread[" << i << "] total size = " << total << endl;
            });
            cout << "work thread[" << i << "] start" << endl;
        }
    }
    if (argc <= 5) {
        cout << "type message to send:" << endl;
        while (g_state.running && (cin >> setw(msgbuf.size()) >> msgbuf.data())) {   // setw bounds the field write
            // setw() bounds the write and terminates it; scan inside the buffer
            // so a missing terminator cannot over-read
            size_t len = 0;
            while (len < msgbuf.size() && msgbuf[len] != '\0')
                ++len;
            if (len == msgbuf.size())
                len = msgbuf.size() - 1;
            len += 1;                                 // include the terminator
            if (g_state.how == TCP) {
                if (!sendAll(ssock, msgbuf.data(), len)) {
                    perror("send");
                    continue;
                }
            } else {
                ::sendto(ssock, msgbuf.data(), len, 0, reinterpret_cast<struct sockaddr*>(&local), sizeof(local));
            }
            cout << "sent [" << msgbuf.data() << "] to " << ip << endl;
        }
    } else {
        g_sentOver = false;
        uint64_t sentSize = 0;
        uint64_t start = getUsecTime();
        g_state.fileno = open(file, O_RDONLY, 0666);
        if (g_state.fileno != -1) {
            long total = lseek(g_state.fileno, 0, SEEK_END);
            lseek(g_state.fileno, 0, SEEK_SET);
            uint64_t current = start;
            uint64_t calcsize = 0;
            ssize_t rdsize = 0;
            size_t chunk = msgbuf.size();          // caplen already clamped and resized during parsing
            while (g_state.running && (rdsize = read(g_state.fileno, msgbuf.data(), chunk)) > 0) { /*Flawfinder: ignore*/
                if (rdsize > static_cast<ssize_t>(chunk)) {
                    // read should never return more than requested; bail out if it does
                    fprintf(stderr, "read beyond buffer: got %zd, expect <= %zu\n", rdsize, chunk);
                    break;
                }
                if (rdsize != static_cast<ssize_t>(chunk)) {
                    fprintf(stdout, "read last size=%zd, expect=%zu: error: %s\n", rdsize, chunk, strerror(errno));
                }
                if (g_state.how == TCP) {
                    if (thrds > 1) {
                        while (queueSize() >= static_cast<size_t>(MAX_QUEUE_SIZE)) {
                            wait(1);                    // Backpressure: wait for workers when queue is full
                        }
                        Message msg;
                        if (!msg.assign(msgbuf.data(), static_cast<size_t>(rdsize), ssock)) {
                            fprintf(stderr, "malloc failed, drop %zd bytes.\n", rdsize);
                            break;
                        }
                        queuePush(std::move(msg));
                    } else {
                        if (!sendAll(ssock, msgbuf.data(), static_cast<size_t>(rdsize))) {
                            perror("send");
                            if (!g_state.running) {     // fd closed by the signal handler
                                break;
                            }
                            continue;
                        }
                        sentSize += static_cast<uint64_t>(rdsize);
                        calcsize += static_cast<uint64_t>(rdsize);
                        if (getUsecTime() - current > 1000000ULL) {
                            g_state.fBps = static_cast<float>(calcsize) / static_cast<float>(getUsecTime() - current) * 1000000.f;
                            g_state.progress = static_cast<float>(sentSize) / static_cast<float>(total);
                            current = getUsecTime();
                            calcsize = 0;
                        }
                    }
                } else {
                    ssize_t sent = ::sendto(ssock, msgbuf.data(), static_cast<size_t>(rdsize), 0,
                        reinterpret_cast<struct sockaddr*>(&local), sizeof(local));
                    if (sent < 0) {
                        perror("sendto");
                        if (!g_state.running) {         // fd closed by the signal handler
                            break;
                        }
                    } else {
                        sentSize += static_cast<uint64_t>(sent);
                    }
                }
            }
            close(g_state.fileno);
        } else {
            perror("open");
        }
        g_sentOver = true;                  // Queuing done; workers exit once the queue drains
        for (auto& w : works) {
            w.join();
        }
        fprintf(stdout, "sent %.3fM over, average speed is %.3f MB/s\n",
            static_cast<double>(sentSize) / 1048576.0,
            static_cast<double>(sentSize) / static_cast<double>(getUsecTime() - start) * 1048576.0 / 1000000.0);
    }
    if (g_state.sock == ssock) {                // skip if the signal handler already closed it
        close(ssock);
        g_state.sock = -1;
    }
    return 0;
}

int main(int argc, char* argv[])
{
    signal(SIGPIPE, SIG_IGN);       // a closed peer must not kill the process mid-send
    signal(SIGINT, signal_stop);

    thread task([]() -> void {
        float lastValue = 0;
        string lastUnit = "";
        while (g_state.running) {
            const float fBps = g_state.fBps.load();
            float value = fBps;
            string unit = "B/s";
            if (fBps >= 1000000.f) {
                value = fBps / 1000000.f;
                unit = "MB/s";
            } else if (fBps >= 1000.f) {
                value = fBps / 1000.f;
                unit = "KB/s";
            }
            if (g_state.bserv) {
                if (lastValue != value || lastUnit != unit) {
                    fprintf(stdout, "recvd speed %.3f %s\r", static_cast<double>(value), unit.c_str());
                    fflush(stdout);
                    lastValue = value;
                    lastUnit = unit;
                }
            } else {
                if (lastValue != value || lastUnit != unit) {
                    fprintf(stdout, "sent %3.3f%% speed %.3f %s\r",
                        static_cast<double>(g_state.progress.load()) * 100.0,
                        static_cast<double>(value), unit.c_str());
                    fflush(stdout);
                    lastValue = value;
                    lastUnit = unit;
                }
            }
            wait(10);
        }
        });

    int status = 0;
#ifndef CLIENT
    status = server(argc, argv);
#else
    status = client(argc, argv);
#endif
    g_state.running = false;
    if (task.joinable()) task.join();
    return status;
}
