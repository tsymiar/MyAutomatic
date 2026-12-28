#include "TransferEngine.h"
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netdb.h>
#include <poll.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/stat.h>
#include <cstring>
#include <cerrno>
#include <chrono>
#include <algorithm>
#include <memory>
#include <vector>
#include <map>
#include <ctime>
#include <sstream>
#include <string>

// 桥接层指向 Swift 控制台，指针读写原子
LogOutputFunc g_logOutputFunc = nullptr;

// ---- 每分片 CRC32 完整性校验 ----
// crc32=0 表示对端不带校验，收发双方跳过

// CRC32（IEEE 反射多项式 0xEDB88320），state=0 为起始，与 zlib 一致
static uint32_t crc32Update(uint32_t state, const char* data, size_t len)
{
    static const struct CrcTable {
        uint32_t v[256];
        CrcTable() {
            for (uint32_t i = 0; i < 256; ++i) {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) {
                    c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
                }
                v[i] = c;
            }
        }
    } table;

    uint32_t c = state ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c = table.v[(c ^ static_cast<uint8_t>(data[i])) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

static void setChunkCrc(FileHeader& h, uint32_t crc)
{
    h.crc32 = crc;
}

static uint32_t getChunkCrc(const FileHeader& h)
{
    return h.crc32;
}

// ---- TCP keepalive 调优 ----
// 10s 空闲 + 5s×3 次，约 25s 检出死连接
static void tuneKeepalive(int sock)
{
    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &opt, sizeof(opt));
#ifdef TCP_KEEPALIVE
    int idleSec = 10;
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPALIVE, &idleSec, sizeof(idleSec));
#endif
#ifdef TCP_KEEPINTVL
    int intvlSec = 5;
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &intvlSec, sizeof(intvlSec));
#endif
#ifdef TCP_KEEPCNT
    int probes = 3;
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes));
#endif
}

static inline void fillHeader(FileHeader& h, uint16_t cmd)
{
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, kProtocolMagic, sizeof(kProtocolMagic));
    h.version = PROTOCOL_VERSION;
    h.cmd = cmd;
}

// 协议头统一按大端(网络字节序)传输
static uint64_t hton64(uint64_t v)
{
    uint32_t hi = htonl((uint32_t)(v >> 32));
    uint32_t lo = htonl((uint32_t)(v & 0xFFFFFFFFu));
    return ((uint64_t)lo << 32) | (uint64_t)hi;
}

static void headerToNet(FileHeader& h)
{
    h.cmd = htons(h.cmd);
    h.fileNameLen = htonl(h.fileNameLen);
    h.fileSize = hton64(h.fileSize);
    h.chunkSize = htonl(h.chunkSize);
    h.chunkCount = htonl(h.chunkCount);
    h.currentChunk = htonl(h.currentChunk);
    h.transSize = hton64(h.transSize);
    h.crc32 = htonl(h.crc32);
}

static void headerToHost(FileHeader& h) { headerToNet(h); }

static bool isMulticastIPv4(uint32_t netAddr)
{
    return (ntohl(netAddr) & 0xF0000000u) == 0xE0000000u;
}

// 剥路径成分，防路径遍历
static std::string sanitizeFileName(const std::string& name)
{
    size_t pos = name.find_last_of("/\\");
    std::string base = (pos != std::string::npos) ? name.substr(pos + 1) : name;

    std::string out;
    out.reserve(base.size());
    for (unsigned char c : base) {
        if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':') {
            out += '_';
        } else {
            out += (char)c;
        }
    }
    if (out.empty() || out == "." || out == "..") {
        out = "received_file";
    }
    if (out.size() > 255) {
        out.resize(255);
    }
    return out;
}

// 统一补 '/' 结尾
static std::string normalizeDir(const std::string& dir)
{
    std::string d = dir.empty() ? "./" : dir;
    if (d.back() != '/' && d.back() != '\\') {
        d += '/';
    }
    return d;
}

// 同名追加 -1/-2，返回未被占用的路径
static std::string uniqueSavePath(const std::string& path, const std::string& name)
{
    const std::string root = normalizeDir(path);
    std::string base = sanitizeFileName(name);

    // 预留 -N 序号空间，不超过 NAME_MAX(255)
    constexpr size_t kNameMax = 255;
    constexpr size_t kSuffixMax = 12;
    if (base.size() > kNameMax - kSuffixMax) {
        base.resize(kNameMax - kSuffixMax);
    }
    std::string stem = base, ext;
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        stem = base.substr(0, dot);
        ext = base.substr(dot);
    }

    std::string candidate = root + base;
    struct stat st {};
    for (int i = 1; stat(candidate.c_str(), &st) == 0; ++i) {
        if (i >= 1000) {
            return "";  // 冲突过多，拒绝覆盖已有文件
        }
        candidate = root + stem + "-" + std::to_string(i) + ext;
    }
    return candidate;
}

// 发满为止；0 成功，-1 失败
static int sendAll(int sock, const void* buf, size_t len)
{
    size_t total = 0;
    while (total < len) {
#ifdef MSG_NOSIGNAL
        ssize_t ret = send(sock, (const char*)buf + total, len - total, MSG_NOSIGNAL);
#else
        ssize_t ret = send(sock, (const char*)buf + total, len - total, 0);
#endif
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            // EAGAIN = 发送超时，continue 会忙等
            return -1;
        }
        if (ret == 0) {
            errno = EPIPE;  // send() 返回 0 不设置 errno
            return -1;
        }
        total += (size_t)ret;
    }
    return 0;
}

// 收满为止：>0 成功 / 0 EOF / -1 超时 / -2 致命
static int recvAll(int sock, void* buf, size_t len)
{
    size_t total = 0;
    while (total < len) {
        ssize_t r = recv(sock, (char*)buf + total, len - total, 0);
        if (r > 0) {
            total += (size_t)r;
            continue;
        }
        if (r == 0) {
            return 0;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return -1;
        }
        if (errno == EINTR) {
            continue;
        }
        // ENOTCONN: 对端已 abort/连接已死（非瞬时），返回 -2 交上层判死关闭。
        [[maybe_unused]] int savedErrno = errno;
        int soErr = 0; socklen_t soLen = sizeof(soErr);
        getsockopt(sock, SOL_SOCKET, SO_ERROR, &soErr, &soLen);
        LOG_WRN("recvAll: recv errno=%d/%s, SO_ERROR=%d/%s",
            savedErrno, strerror(savedErrno), soErr, soErr ? strerror(soErr) : "(none)");
        return -2;
    }
    return (int)total;
}

static uint64_t epochMillis()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

void ClientSessionMgr::addSession(int sock, const std::string& ip, unsigned short port)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::unique_ptr<ClientSession> session(new ClientSession());
    session->sock = sock;
    session->clientIp = ip;
    session->clientPort = port;
    session->active = true;
    m_sessions[sock] = std::move(session);

    auto it = std::find_if(m_recent.begin(), m_recent.end(),
        [&ip](const ClientInfo& c) { return c.ip == ip; });
    if (it == m_recent.end()) {
        if (m_recent.size() >= 20) {
            auto oldest = std::min_element(m_recent.begin(), m_recent.end(),
                [](const ClientInfo& a, const ClientInfo& b) {
                    return a.lastSeenMs < b.lastSeenMs;
                });
            m_recent.erase(oldest);
        }
        ClientInfo info;
        info.ip = ip;
        info.port = port;
        info.online = true;
        info.lastSeenMs = epochMillis();
        m_recent.push_back(info);
    } else {
        it->port = port;
        it->online = true;
        it->lastSeenMs = epochMillis();
    }
}

void ClientSessionMgr::removeSession(int sock)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_sessions.find(sock);
    if (it != m_sessions.end()) {
        if (it->second && it->second->recvFile.is_open()) {
            it->second->recvFile.close();
        }
        m_sessions.erase(it);
    }
    // 按剩余会话重算在线状态
    for (auto& c : m_recent) {
        c.online = std::any_of(m_sessions.begin(), m_sessions.end(),
            [&c](const std::pair<const int, std::unique_ptr<ClientSession>>& pair) {
                return pair.second && pair.second->clientIp == c.ip;
            });
    }
}

ClientSession* ClientSessionMgr::getSession(int sock)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_sessions.find(sock);
    if (it != m_sessions.end()) {
        return it->second.get();
    }
    return nullptr;
}

bool ClientSessionMgr::isReceivingPath(const std::string& filePath) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& pair : m_sessions) {
        const auto& s = pair.second;
        if (s && s->recvFile.is_open() && s->currentFilePath == filePath) {
            return true;
        }
    }
    return false;
}

void ClientSessionMgr::closeAllSockets()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto& pair : m_sessions) {
        if (pair.second && pair.second->sock >= 0) {
            // 仅 shutdown 唤醒 recv；close 由 clientHandler 独占，防误关复用 fd
            LOG_INF("closeAllSockets: waking client %s:%d (fd=%d)",
                pair.second->clientIp.c_str(), pair.second->clientPort, pair.second->sock);
            shutdown(pair.second->sock, SHUT_RDWR);
        }
    }
}

std::vector<ClientInfo> ClientSessionMgr::recentClients() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ClientInfo> out = m_recent;
    // recvFile 打开中才算正在接收
    for (auto& c : out) {
        for (auto& pair : m_sessions) {
            const auto& s = pair.second;
            if (s && s->clientIp == c.ip && s->recvFile.is_open()
                && !s->pendingFileName.empty()) {
                c.transferringFile = s->pendingFileName;
                c.transferredBytes = s->transSize;
                c.totalBytes = s->pendingFileSize;
                break;
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const ClientInfo& a, const ClientInfo& b) {
        return a.lastSeenMs > b.lastSeenMs;
        });
    return out;
}

size_t ClientSessionMgr::recentCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_recent.size();
}

TransferEngine::TransferEngine()
    : m_serverSock(-1)
    , m_clientSock(-1)
    , m_serverRunning(false)
    , m_connected(false)
    , m_backoffEnabled(false)
    , m_serverPort(0)
{}

TransferEngine::~TransferEngine()
{
    conceal(nullptr);
    closeFtfServer(" by itself.");
    disconnect();
}

void TransferEngine::setSavePath(const std::string& path)
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    m_savePath = path;
}

void TransferEngine::setProgressCallback(ProgressCallback callback)
{
    m_progressCallback.set(std::move(callback));
}

std::string TransferEngine::savePath() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_savePath;
}

void TransferEngine::setBackoffEnabled(bool enabled)
{
    m_backoffEnabled.store(enabled);
}

int TransferEngine::createServerSocket(unsigned short port)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        LOG_ERR("socket() failed: %s", strerror(errno));
        return -1;
    }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
#ifdef SO_NOSIGPIPE
    setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &opt, sizeof(opt));
#endif

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOG_ERR("bind() failed: %s", strerror(errno));
        close(sock);
        return -2;
    }

    if (listen(sock, 5) < 0) {
        LOG_ERR("listen() failed: %s", strerror(errno));
        close(sock);
        return -3;
    }

    int flags = fcntl(sock, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    }

    LOG_INF("TransferEngine server start listening on port %d", port);
    return sock;
}

int TransferEngine::createClientSocket(const std::string& ip, unsigned short port)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        LOG_ERR("socket() failed: %s", strerror(errno));
        return -1;
    }

    // 尽早探测死连接，禁用 Nagle
    tuneKeepalive(sock);
    int opt = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
#ifdef SO_NOSIGPIPE
    setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &opt, sizeof(opt));
#endif

    // 发送超时，避免对端不读时永久阻塞
    struct timeval sndTv;
    sndTv.tv_sec = SEND_TIMEOUT_SEC;
    sndTv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &sndTv, sizeof(sndTv));

    // 接收超时，建连时设一次
    struct timeval rcvTv;
    rcvTv.tv_sec = RECV_RESP_TIMEOUT_MS / 1000;
    rcvTv.tv_usec = (RECV_RESP_TIMEOUT_MS % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &rcvTv, sizeof(rcvTv));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);

    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0) {
        struct addrinfo hints {}, * res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        int ga = getaddrinfo(ip.c_str(), nullptr, &hints, &res);
        if (ga != 0 || res == nullptr) {
            LOG_ERR("getaddrinfo() failed: %s -> %s", ip.c_str(), gai_strerror(ga));
            close(sock);
            return -2;
        }
        memcpy(&addr.sin_addr, &((struct sockaddr_in*)res->ai_addr)->sin_addr, sizeof(addr.sin_addr));
        freeaddrinfo(res);
    }

    // 非阻塞 connect + poll 限时，避免 macOS 长挂
    int origFlags = fcntl(sock, F_GETFL, 0);
    if (origFlags < 0) {
        LOG_ERR("fcntl(F_GETFL) failed: %s", strerror(errno));
        close(sock);
        return -3;
    }
    fcntl(sock, F_SETFL, origFlags | O_NONBLOCK);

    int ret = connect(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    if (ret < 0 && errno != EINPROGRESS) {
        LOG_ERR("connect() to %s:%u immediate fail: %s", ip.c_str(), port, strerror(errno));
        close(sock);
        return -3;
    }

    if (ret < 0) {
        struct pollfd pfd;
        pfd.fd = sock;
        pfd.events = POLLOUT;

        int pr = poll(&pfd, 1, CONNECT_TIMEOUT_MS);
        if (pr == 0) {
            LOG_ERR("connect() to %s:%u timed out after %d ms",
                ip.c_str(), port, CONNECT_TIMEOUT_MS);
            close(sock);
            return -3;
        }
        if (pr < 0) {
            LOG_ERR("poll() failed: %s", strerror(errno));
            close(sock);
            return -3;
        }

        int sockErr = 0;
        socklen_t len = sizeof(sockErr);
        if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &sockErr, &len) < 0 || sockErr != 0) {
            LOG_ERR("connect() to %s:%u failed: %s",
                ip.c_str(), port, sockErr ? strerror(sockErr) : "getsockopt error");
            close(sock);
            return -3;
        }
    }

    if (fcntl(sock, F_SETFL, origFlags) < 0) {
        LOG_ERR("fcntl(F_SETFL) restore failed: %s", strerror(errno));
        close(sock);
        return -3;
    }

    LOG_INF("TransferEngine connected-to %s:%u", ip.c_str(), port);
    return sock;
}

int TransferEngine::startFtfServer(unsigned short port)
{
    if (m_serverRunning.load()) {
        LOG_WRN("TransferEngine server already running");
        return 0;
    }

    int sock = createServerSocket(port);
    if (sock < 0) {
        m_serverSock = -1;
        return sock;
    }
    m_serverSock = sock;

    m_serverRunning.store(true);
    m_listenPort = port;   // 信标通告端口
    m_serverPort = port;   // 远端端口，连接时覆写

    m_serverThread = std::thread(&TransferEngine::fileServerProcess, this);
    if (m_discoveryEnabled.load()) {
        startBroadcast();
    }
    return 0;
}

void TransferEngine::closeFtfServer(const char* who)
{
    m_serverRunning.store(false);

    stopBroadcast();

    m_sessionMgr.closeAllSockets();

    // shutdown 唤醒 accept，close 延后到线程退出
    if (m_serverSock >= 0) {
        shutdown(m_serverSock, SHUT_RDWR);
    }

    if (m_serverThread.joinable()) {
        m_serverThread.join();
    }

    if (m_serverSock >= 0) {
        close(m_serverSock);
        m_serverSock = -1;
    }

    // 等 clientHandler 退出再析构，防悬垂 this
    {
        std::lock_guard<std::mutex> lock(m_clientThreadMutex);
        for (std::future<void>& f : m_clientFutures) {
            if (f.valid()) {
                f.wait();
            }
        }
        m_clientFutures.clear();
    }

    LOG_INF("TransferEngine Server Exit%s", who ? who : "");
}

// ── LAN 自动发现：周期性广播信标 ────────────────────────────────────────────

std::string TransferEngine::resolveLocalIP()
{
    std::string addr;
    struct ifaddrs* ifaddr = nullptr;
    if (getifaddrs(&ifaddr) != 0) {
        return addr;
    }
    for (struct ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
        if (ifa->ifa_addr == nullptr) continue;
        if (ifa->ifa_addr->sa_family != AF_INET) continue;
        const int flags = ifa->ifa_flags;
        if ((flags & IFF_UP) == 0) continue;
        const std::string name = ifa->ifa_name ? ifa->ifa_name : "";
        // 跳过回环与隧道/链路本地虚拟网卡
        if (name.rfind("lo", 0) == 0 || name.rfind("utun", 0) == 0
            || name.rfind("llw", 0) == 0) continue;
        char host[NI_MAXHOST] = { 0 };
        if (getnameinfo(ifa->ifa_addr, sizeof(struct sockaddr_in), host,
            sizeof(host), nullptr, 0, NI_NUMERICHOST) == 0) {
            addr = host;
            if (name == "en0") break;  // 优先 en0（主 Wi‑Fi/以太网）
        }
    }
    freeifaddrs(ifaddr);
    return addr;
}

void TransferEngine::setBindInterface(const std::string& ifname)
{
    std::lock_guard<std::mutex> lock(m_bindMutex);
    m_bindInterface = ifname;
}

bool TransferEngine::setDiscoveryEndpoint(const std::string& address, uint16_t port)
{
    uint32_t addr = INADDR_BROADCAST;
    if (!address.empty() && address != "255.255.255.255") {
        struct in_addr parsed {};
        if (inet_pton(AF_INET, address.c_str(), &parsed) != 1) {
            LOG_ERR("discovery address invalid: %s", address.c_str());
            return false;
        }
        // 0.0.0.0 视作广播
        addr = (parsed.s_addr == INADDR_ANY) ? INADDR_BROADCAST : parsed.s_addr;
    }
    const uint16_t udpPort = port == 0 ? DISCOVERY_PORT : port;
    m_discoveryAddr.store(addr);
    m_discoveryPort.store(udpPort);
    LOG_INF("LAN discovery endpoint: %s:%u",
        address.empty() ? "255.255.255.255" : address.c_str(), (unsigned)udpPort);
    return true;
}

std::string TransferEngine::bindInterfaceSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_bindMutex);
    return m_bindInterface;
}

std::string TransferEngine::resolveBindIP() const
{
    const std::string iface = bindInterfaceSnapshot();
    if (iface.empty()) {
        return resolveLocalIP();
    }
    std::string ip = interfaceIPv4(iface);
    if (ip.empty()) {
        LOG_WRN("bind interface '%s' has no IPv4 address", iface.c_str());
    }
    return ip;
}

std::string TransferEngine::interfaceIPv4(const std::string& ifname)
{
    std::string ip;
    struct ifaddrs* ifaddr = nullptr;
    if (getifaddrs(&ifaddr) != 0) {
        return ip;
    }
    for (struct ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if ((ifa->ifa_flags & IFF_UP) == 0) continue;
        if (!ifa->ifa_name || ifname != ifa->ifa_name) continue;
        char host[NI_MAXHOST] = { 0 };
        if (getnameinfo(ifa->ifa_addr, sizeof(struct sockaddr_in), host,
            sizeof(host), nullptr, 0, NI_NUMERICHOST) == 0) {
            ip = host;
            break;
        }
    }
    freeifaddrs(ifaddr);
    return ip;
}

bool TransferEngine::bindSocketToInterface(int sock) const
{
    const std::string iface = bindInterfaceSnapshot();
    if (iface.empty()) {
        return true;
    }
    unsigned int idx = if_nametoindex(iface.c_str());
    if (idx == 0) {
        LOG_WRN("bindSocket: interface '%s' not found", iface.c_str());
        return false;
    }
#if defined(__APPLE__)
    if (setsockopt(sock, IPPROTO_IP, IP_BOUND_IF, &idx, sizeof(idx)) != 0) {
        LOG_WRN("bindSocket: IP_BOUND_IF(%s) failed: %s", iface.c_str(), strerror(errno));
        return false;
    }
#elif defined(SO_BINDTODEVICE)
    if (setsockopt(sock, SOL_SOCKET, SO_BINDTODEVICE,
        iface.c_str(), (socklen_t)iface.size()) != 0) {
        LOG_WRN("bindSocket: SO_BINDTODEVICE(%s) failed (needs root?): %s",
            iface.c_str(), strerror(errno));
        return false;
    }
#endif
    LOG_INF("LAN traffic pinned to interface %s", iface.c_str());
    return true;
}

void TransferEngine::setDiscoveryEnabled(bool enabled)
{
    m_discoveryEnabled.store(enabled);
    if (m_serverRunning.load()) {
        if (enabled) {
            startBroadcast();
        } else {
            stopBroadcast();
        }
    }
}

int TransferEngine::startBroadcast()
{
    std::lock_guard<std::mutex> lock(m_broadcastMutex);
    if (m_broadcastRunning.exchange(true)) {
        return 0;  // 已广播
    }
    m_announceIp = resolveBindIP();
    // m_serverPort 会被连接覆写，用 m_listenPort
    m_announcePort = m_listenPort;

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        LOG_ERR("startBroadcast: socket() failed: %s", strerror(errno));
        m_broadcastRunning.store(false);
        return -1;
    }
    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt));
    const uint32_t group = m_discoveryAddr.load();
    if (isMulticastIPv4(group)) {
        unsigned char ttl = 32;
        setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        // 关回环：不收自己的信标
        unsigned char loop = 0;
        setsockopt(sock, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
        const std::string srcIp = resolveBindIP();
        struct in_addr ifAddr {};
        if (!srcIp.empty() && inet_pton(AF_INET, srcIp.c_str(), &ifAddr) == 1) {
            setsockopt(sock, IPPROTO_IP, IP_MULTICAST_IF, &ifAddr, sizeof(ifAddr));
        }
    }

    // 优先绑设备，否则绑源 IP
    if (!bindInterfaceSnapshot().empty()) {
        bindSocketToInterface(sock);
        if (!m_announceIp.empty()) {
            struct sockaddr_in src {};
            src.sin_family = AF_INET;
            src.sin_port = 0;
            inet_pton(AF_INET, m_announceIp.c_str(), &src.sin_addr);
            if (bind(sock, reinterpret_cast<struct sockaddr*>(&src), sizeof(src)) != 0) {
                LOG_WRN("startBroadcast: bind source %s failed: %s",
                    m_announceIp.c_str(), strerror(errno));
            }
        }
    }
    m_broadcastSock = sock;

    m_broadcastThread = std::thread(&TransferEngine::broadcastLoop, this);
    LOG_INF("LAN discovery beacon started: udp/%u, advertising tcp/%u (%s)",
        (unsigned)m_discoveryPort.load(), (unsigned)m_announcePort,
        m_announceIp.empty() ? "no local IP" : m_announceIp.c_str());
    return 0;
}

void TransferEngine::stopBroadcast()
{
    std::lock_guard<std::mutex> lock(m_broadcastMutex);
    if (!m_broadcastRunning.exchange(false)) {
        return;
    }
    // 先 join 再 close，防 fd 复用误写
    if (m_broadcastThread.joinable()) {
        m_broadcastThread.join();
    }
    if (int fd = m_broadcastSock.exchange(-1); fd >= 0) {
        close(fd);
    }
    LOG_INF("LAN discovery beacon has stopped");
}

void TransferEngine::broadcastLoop()
{
    struct sockaddr_in dest {};
    dest.sin_family = AF_INET;
    dest.sin_port = htons(m_discoveryPort.load());
    dest.sin_addr.s_addr = m_discoveryAddr.load();
    // 组播端点下同时保留全网广播
    const bool alsoBroadcast = isMulticastIPv4(dest.sin_addr.s_addr);
    struct sockaddr_in bcastDest = dest;
    bcastDest.sin_addr.s_addr = INADDR_BROADCAST;

    struct sockaddr_in subnetDest = dest;
    bool hasSubnet = false;
    if (!m_announceIp.empty()) {
        struct in_addr local {};
        if (inet_pton(AF_INET, m_announceIp.c_str(), &local) == 1) {
            subnetDest.sin_addr.s_addr = htonl((ntohl(local.s_addr) & 0xFFFFFF00u) | 0xFFu);
            hasSubnet = true;
        }
    }

    // 信标内容固定，只拼一次："<MAGIC> <版本> <tcp端口>\n"
    char beacon[128];
    int len = snprintf(beacon, sizeof(beacon), "%s %d %u\n",
        DISCOVERY_MAGIC, (int)PROTOCOL_VERSION, (unsigned)m_announcePort);
    if (len < 0) len = 0;
    if (len > (int)sizeof(beacon) - 1) len = (int)sizeof(beacon) - 1;
    std::string payload(beacon, (size_t)len);

    int burst = 3;
    int primaryFailures = 0;
    bool primaryUnreachable = false;
    constexpr auto kBeaconLogInterval = std::chrono::seconds(30);
    auto lastBeaconLog = std::chrono::steady_clock::now() - kBeaconLogInterval;
    unsigned long long beaconLogSeq = 0;
    while (m_broadcastRunning.load()) {
        if (!primaryUnreachable) {
            ssize_t sent = sendto(m_broadcastSock, payload.c_str(), payload.size(), 0,
                reinterpret_cast<struct sockaddr*>(&dest), sizeof(dest));
            if (sent < 0) {
                if (errno == EHOSTUNREACH || errno == ENETUNREACH || errno == ENETDOWN) {
                    if (++primaryFailures >= 3) {
                        LOG_WRN("beacon target unreachable: %s — using broadcast targets only",
                            strerror(errno));
                        primaryUnreachable = true;
                    } else {
                        LOG_DBG("beacon target unreachable (%d/3): %s",
                            primaryFailures, strerror(errno));
                    }
                } else {
                    LOG_DBG("broadcast sendto failed: %s", strerror(errno));
                }
            } else {
                primaryFailures = 0;
                auto current = std::chrono::steady_clock::now();
                if (current - lastBeaconLog >= kBeaconLogInterval) {
                    lastBeaconLog = current;
                    LOG_DBG("broadcast beacon sent #%llu: '%s'",
                        ++beaconLogSeq, payload.c_str());
                }
            }
        }
        if (hasSubnet) {
            sendto(m_broadcastSock, payload.c_str(), payload.size(), 0,
                reinterpret_cast<struct sockaddr*>(&subnetDest), sizeof(subnetDest));
        }
        if (alsoBroadcast) {
            sendto(m_broadcastSock, payload.c_str(), payload.size(), 0,
                reinterpret_cast<struct sockaddr*>(&bcastDest), sizeof(bcastDest));
        }
        if (burst > 0) {
            --burst;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        // 分段休眠，便于及时停止
        for (int waited = 0; waited < DISCOVERY_INTERVAL_MS && m_broadcastRunning.load();
            waited += 100) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

// ── LAN 自动发现：客户端信标监听 ────────────────────────────────────────────

std::shared_ptr<std::atomic<bool>> TransferEngine::startDiscovery(
    std::function<void(const std::string& ip, unsigned short port)> onDiscovery)
{
    std::lock_guard<std::mutex> lock(m_discoveryLifecycleMutex);
    if (m_discoveryRunning.exchange(true)) {
        std::lock_guard<std::mutex> lock(m_discoveryMutex);
        m_discoveryCb = std::move(onDiscovery);
        return m_discoveryToken;
    }
    {
        std::lock_guard<std::mutex> lock(m_discoveryMutex);
        m_discoveryCb = std::move(onDiscovery);
    }

    // Bind synchronously so the caller knows if it came up.
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        LOG_ERR("startDiscovery: socket() failed: %s", strerror(errno));
        m_discoveryRunning.store(false);
        return nullptr;
    }
    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
    setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif
    // Periodic wakeup so stop is observed even if close() doesn't interrupt recvfrom.
    struct timeval rcvTimeout {};
    rcvTimeout.tv_sec = 0;
    rcvTimeout.tv_usec = 500 * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &rcvTimeout, sizeof(rcvTimeout));
    bindSocketToInterface(sock);

    const uint16_t udpPort = m_discoveryPort.load();
    const uint32_t group = m_discoveryAddr.load();
    const bool multicast = isMulticastIPv4(group);
    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(udpPort);
    // 广播/组播绑 INADDR_ANY；单播只绑对应本地地址。
    addr.sin_addr.s_addr = (group == INADDR_BROADCAST || multicast)
        ? htonl(INADDR_ANY) : group;
    if (bind(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOG_ERR("startDiscovery: bind() udp/%u failed: %s",
            (unsigned)udpPort, strerror(errno));
        close(sock);
        m_discoveryRunning.store(false);
        return nullptr;
    }
    if (multicast) {
        struct ip_mreq mreq {};
        mreq.imr_multiaddr.s_addr = group;
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        const std::string ifIp = resolveBindIP();
        if (!ifIp.empty()) inet_pton(AF_INET, ifIp.c_str(), &mreq.imr_interface);
        if (setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
            LOG_ERR("startDiscovery: IP_ADD_MEMBERSHIP failed: %s", strerror(errno));
            close(sock);
            m_discoveryRunning.store(false);
            return nullptr;
        }
    }
    m_discoverySock = sock;

    auto token = std::make_shared<std::atomic<bool>>(true);
    m_discoveryToken = token;
    m_discoveryThread = std::thread(&TransferEngine::discoveryLoop, this, token);
    LOG_INF("LAN discovery listener started on udp/%u (%s)", (unsigned)udpPort,
        multicast ? "multicast" : "broadcast");
    return token;
}

void TransferEngine::conceal(std::shared_ptr<std::atomic<bool>> token)
{
    std::lock_guard<std::mutex> lock(m_discoveryLifecycleMutex);
    if (token) {
        token->store(false);
    }
    // Stop the live token too, in case close() doesn't wake recvfrom.
    if (m_discoveryToken) {
        m_discoveryToken->store(false);
    }
    if (!m_discoveryRunning.exchange(false)) {
        return;
    }
    // 先 join 再 close，防 fd 复用误读
    if (m_discoveryThread.joinable()) {
        m_discoveryThread.join();
    }
    if (int fd = m_discoverySock.exchange(-1); fd >= 0) {
        close(fd);
    }
    {
        std::lock_guard<std::mutex> lock(m_discoveryMutex);
        m_discoveryCb = nullptr;
    }
    m_discoveryToken.reset();
    LOG_INF("LAN discovery listener paused");
}

void TransferEngine::discoveryLoop(std::shared_ptr<std::atomic<bool>> token)
{
    const int sock = m_discoverySock.load();
    if (sock < 0) {
        m_discoveryRunning.store(false);
        return;
    }

    char buf[512];
    while (token->load()) {
        struct sockaddr_in from {};
        socklen_t fromLen = sizeof(from);
        ssize_t n = recvfrom(sock, buf, sizeof(buf) - 1, 0,
            reinterpret_cast<struct sockaddr*>(&from), &fromLen);
        if (n == 0) continue;  // 零长数据报：忽略
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;  // SO_RCVTIMEO tick
            break;  // socket 被关（conceal）或出错
        }
        buf[n] = '\0';

        // 用源 IP 作为对端地址
        char srcIp[INET_ADDRSTRLEN] = { 0 };
        inet_ntop(AF_INET, &from.sin_addr, srcIp, sizeof(srcIp));

        std::string msg(buf);
        while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r')) {
            msg.pop_back();
        }
        std::istringstream iss(msg);
        std::string magic;
        int version = 0;
        unsigned port = 0;
        if (!(iss >> magic >> version >> port) || magic != DISCOVERY_MAGIC) {
            continue;  // 非本机信标，忽略
        }
        if (version != PROTOCOL_VERSION) continue;  // 版本不同不互通
        if (port == 0 || port > 65535) continue;

        std::function<void(const std::string&, unsigned short)> cb;
        {
            std::lock_guard<std::mutex> lock(m_discoveryMutex);
            cb = m_discoveryCb;
        }
        if (cb) {
            cb(std::string(srcIp), (unsigned short)port);
        }
    }

    if (m_discoverySock.exchange(-1) == sock) {
        close(sock);
    }
}

int TransferEngine::connectToServer(const std::string& ip, unsigned short port)
{
    if (m_connected.load()) {
        disconnect();
    }

    m_clientSock = createClientSocket(ip, port);
    if (m_clientSock < 0) {
        return m_clientSock;
    }

    m_serverIp = ip;
    m_serverPort = port;
    m_connected.store(true);
    return 0;
}

void TransferEngine::disconnect()
{
    m_connected.store(false);

    // 持发送锁关 fd 防复用误发；先 shutdown 唤醒 recv
    {
        std::lock_guard<std::mutex> lock(m_sendMutex);
        if (m_clientSock >= 0) {
            LOG_INF("TransferEngine disconnected from %s:%d (fd=%d)",
                m_serverIp.c_str(), m_serverPort, (int)m_clientSock);
            shutdown(m_clientSock, SHUT_RDWR);
            close(m_clientSock);
            m_clientSock = -1;
        }
    }
}

void TransferEngine::cancelTransfer()
{
    std::shared_ptr<std::atomic<bool>> flag;
    {
        std::lock_guard<std::mutex> lock(m_cancelMutex);
        flag = m_activeCancel.lock();
    }
    if (flag) {
        flag->store(true);
        LOG_INF("cancel requested — takes effect at next chunk boundary");
    } else {
        LOG_WRN("cancel requested but no active client transfer");
    }
}

std::shared_ptr<std::atomic<bool>> TransferEngine::beginTransfer()
{
    auto flag = std::make_shared<std::atomic<bool>>(false);
    std::lock_guard<std::mutex> lock(m_cancelMutex);
    m_activeCancel = flag;
    return flag;
}

// 记录半截文件（上限 64），待 CMD_DELETE 删除
void TransferEngine::recordCancelledPartial(const std::string& name, const std::string& path)
{
    struct stat st { };
    if (name.empty() || path.empty()
        || stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_partialMutex);
    while (m_cancelledPartials.size() >= 64) {
        m_cancelledPartials.erase(m_cancelledPartials.begin());
    }
    m_cancelledPartials[name] = path;
}

int TransferEngine::deletePartialFile(const std::string& fileName)
{
    if (fileName.empty()) {
        LOG_ERR("deletePartialFile: empty fileName");
        return -1;
    }
    if (!m_connected.load()) {
        LOG_ERR("deletePartialFile: not connected");
        return -2;
    }

    // header + filename 持锁按序发出
    FileHeader header{ };
    fillHeader(header, CMD_DELETE);
    header.fileNameLen = (uint32_t)fileName.size();

    FileHeader netHeader = header;
    headerToNet(netHeader);
    {
        std::lock_guard<std::mutex> lock(m_sendMutex);
        if (m_clientSock < 0) {
            LOG_ERR("deletePartialFile: client socket closed");
            return -2;
        }
        if (sendAll(m_clientSock, &netHeader, sizeof(netHeader)) < 0 ||
            sendAll(m_clientSock, fileName.c_str(), fileName.size()) < 0) {
            LOG_ERR("sendAll(delete request) failed: %s", strerror(errno));
            return -3;
        }
    }
    LOG_INF("deletePartialFile: requested deletion of \"%s\" on peer", fileName.c_str());
    return 0;
}

void TransferEngine::fileServerProcess()
{
    struct sockaddr_in clientAddr {};
    socklen_t addrLen = sizeof(clientAddr);

    while (m_serverRunning.load()) {
        // shutdown 未必唤醒 accept，靠 poll 超时退出
        struct pollfd pfd {};
        pfd.fd = m_serverSock;
        pfd.events = POLLIN;
        int ready = poll(&pfd, 1, 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            if (!m_serverRunning.load()) break;
            LOG_ERR("poll(listen socket) failed: %s", strerror(errno));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        if (ready == 0) continue;
        if (!m_serverRunning.load()) break;

        int clientSock = accept(m_serverSock, reinterpret_cast<struct sockaddr*>(&clientAddr), &addrLen);
        if (clientSock < 0) {
            if (!m_serverRunning.load()) {
                break;  // closeFtfServer 已关监听 socket
            }
            if (errno == EINTR || errno == ECONNABORTED
                || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;  // 瞬时错误，直接重试
            }
            LOG_ERR("accept() failed: %s", strerror(errno));
            // 资源类瞬时错误：稍等重试，不退出
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        char ipStr[INET_ADDRSTRLEN];
        unsigned short clientPort = ntohs(clientAddr.sin_port);
        inet_ntop(AF_INET, &clientAddr.sin_addr, ipStr, sizeof(ipStr));

        // MSG_PEEK 探测死连接；EAGAIN 为空闲
        int probeFlags = fcntl(clientSock, F_GETFL, 0);
        if (probeFlags >= 0) {
            fcntl(clientSock, F_SETFL, probeFlags | O_NONBLOCK);
        }
        char probeByte = 0;
        ssize_t probe = recv(clientSock, &probeByte, 1, MSG_PEEK);
        int probeErrno = errno;  // 还原 flags 前快照 errno
        if (probeFlags >= 0 && fcntl(clientSock, F_SETFL, probeFlags) < 0) {
            LOG_WRN("client %s:%d restore blocking flags failed: %s — dropping fd=%d",
                ipStr, clientPort, strerror(errno), clientSock);
            close(clientSock);
            continue;
        }
        if (probe == 0) {
            LOG_WRN("client %s:%d already closed (EOF) — dropping fd=%d", ipStr, clientPort, clientSock);
            close(clientSock);
            continue;
        }
        if (probe < 0 && probeErrno != EAGAIN && probeErrno != EWOULDBLOCK && probeErrno != EINTR) {
            LOG_WRN("client %s:%d dead on arrival (errno=%d/%s) — dropping fd=%d",
                ipStr, clientPort, probeErrno, strerror(probeErrno), clientSock);
            close(clientSock);
            continue;
        }

        // Nagle 关闭；keepalive 参数见 tuneKeepalive
        int opt = 1;
        tuneKeepalive(clientSock);
        setsockopt(clientSock, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
#ifdef SO_NOSIGPIPE
        setsockopt(clientSock, SOL_SOCKET, SO_NOSIGPIPE, &opt, sizeof(opt));
#endif

        struct timeval sndTv;
        sndTv.tv_sec = SEND_TIMEOUT_SEC;
        sndTv.tv_usec = 0;
        setsockopt(clientSock, SOL_SOCKET, SO_SNDTIMEO, &sndTv, sizeof(sndTv));

        // 接收超时只设一次
        struct timeval rcvTv;
        rcvTv.tv_sec = RECV_POLL_TIMEOUT_MS / 1000;
        rcvTv.tv_usec = (RECV_POLL_TIMEOUT_MS % 1000) * 1000;
        setsockopt(clientSock, SOL_SOCKET, SO_RCVTIMEO, &rcvTv, sizeof(rcvTv));

        std::lock_guard<std::mutex> lock(m_clientThreadMutex);
        // 回收已结束任务，防长期堆积
        m_clientFutures.erase(
            std::remove_if(m_clientFutures.begin(), m_clientFutures.end(),
                [](std::future<void>& f) {
                    return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                }),
            m_clientFutures.end());
        m_clientFutures.push_back(std::async(std::launch::async,
            &TransferEngine::clientHandler, this, clientSock, std::string(ipStr), clientPort));
    }
}

void TransferEngine::clientHandler(int sock, const std::string& clientIp, unsigned short clientPort)
{
    LOG_INF("clientHandler START fd=%d from %s:%u", sock, clientIp.c_str(), clientPort);

    // 显式设为阻塞模式，消除平台差异
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags < 0) {
        LOG_ERR("clientHandler fd=%d fcntl(F_GETFL) failed: %d/%s — fd already invalid, exiting",
            sock, errno, strerror(errno));
        close(sock);
        m_sessionMgr.removeSession(sock);
        return;
    }
    if (flags & O_NONBLOCK) {
        LOG_WRN("clientHandler fd=%d was O_NONBLOCK, forcing blocking mode", sock);
        if (fcntl(sock, F_SETFL, flags & ~O_NONBLOCK) < 0) {
            LOG_ERR("clientHandler fd=%d fcntl(F_SETFL) failed: %d/%s — closing",
                sock, errno, strerror(errno));
            close(sock);
            m_sessionMgr.removeSession(sock);
            return;
        }
    }

    m_sessionMgr.addSession(sock, clientIp, clientPort);
    ClientSession* session = m_sessionMgr.getSession(sock);
    if (!session) {
        LOG_ERR("clientHandler fd=%d getSession returned null — closing", sock);
        close(sock);
        return;
    }

    if (m_progressCallback) {
        m_progressCallback(0, 0, "Client connected from " + clientIp + ":" + std::to_string(clientPort),
            FT_EVT_SESSION_OPENED);
    }

    std::string statusPrefix = "[" + clientIp + ":" + std::to_string(clientPort) + "] ";

    // ENOTCONN/EBADF 重试不自愈，超限后判死
    static constexpr int ENOTCONN_RETRY_MAX = 3;
    static constexpr int ENOTCONN_RETRY_DELAY_US = 20000;
    static constexpr int BACKOFF_RETRY_MAX = 16;
    static constexpr int BACKOFF_BASE_DELAY_US = 10000;    // 指数退避：起始 10ms，逐次翻倍
    int enotconnRetries = 0;
    int lastLoggedPct = -1;
    int lastProgressPct = -1;   // 1% 步进去重，避免逐片刷新 UI
    auto lastSpeedTime = std::chrono::steady_clock::now();
    uint64_t lastSpeedBytes = 0;

    while (m_serverRunning.load() && session->active.load()) {
        FileHeader header{ };
        int ret = recvAll(sock, &header, sizeof(header));
        if (ret <= 0) {
            if (ret == -1) {
                LOG_DBG("%s recv header timeout (%dms) — retry", statusPrefix.c_str(), RECV_POLL_TIMEOUT_MS);
                enotconnRetries = 0;  // 超时后重置 ENOTCONN 计数器
                continue;
            }
            if (ret == -2) {
                const bool backoff = m_backoffEnabled.load();
                const int retryMax = backoff ? BACKOFF_RETRY_MAX : ENOTCONN_RETRY_MAX;
                if (enotconnRetries < retryMax) {
                    ++enotconnRetries;
                    long delayUs = backoff
                        ? (long)(BACKOFF_BASE_DELAY_US * (1LL << (enotconnRetries - 1)))
                        : (long)ENOTCONN_RETRY_DELAY_US;
                    LOG_WRN("%s recv header ENOTCONN/EBADF, retry %d/%d after %ldus (backoff=%d)",
                        statusPrefix.c_str(), enotconnRetries, retryMax, delayUs, (int)backoff);
                    // tv_nsec < 1e9，整秒拆到 tv_sec
                    timespec nap;
                    nap.tv_sec = (time_t)(delayUs / 1000000);
                    nap.tv_nsec = (long)((delayUs % 1000000) * 1000);
                    nanosleep(&nap, nullptr);
                    continue;
                }
                // 重试耗尽：判对端断开
                LOG_WRN("%s recv header ENOTCONN persists after %d retries — peer aborted, closing (fd=%d)",
                    statusPrefix.c_str(), retryMax, sock);
                break;
            }
            if (ret == 0) {
                LOG_INF("%s recv header: EOF — client disconnected (fd=%d)",
                    statusPrefix.c_str(), sock);
            } else {
                LOG_WRN("%s recv header failed: ret=%d (fd=%d) — see recvAll log above",
                    statusPrefix.c_str(), ret, sock);
            }
            break;
        }
        enotconnRetries = 0;

        headerToHost(header);

        if (memcmp(header.magic, kProtocolMagic, sizeof(kProtocolMagic)) != 0) {
            LOG_ERR("%s invalid magic number: 0x%08x, expect 0x%08x, client disconnected", statusPrefix.c_str(), *reinterpret_cast<uint32_t*>(header.magic), *reinterpret_cast<const uint32_t*>(kProtocolMagic));
            break;
        }

        // CMD_DATA 按 1% 打日志，避免刷屏
        if (header.cmd != CMD_DATA) {
            LOG_INF("%s Received command: %d", statusPrefix.c_str(), header.cmd);
        }
        switch (header.cmd) {
        case CMD_REQUEST: {
            // 校验长度，防伪造分配
            if (header.fileNameLen == 0 || header.fileNameLen > MAX_FILE_NAME_LEN) {
                LOG_ERR("%s invalid fileNameLen=%u (max %u) — closing",
                    statusPrefix.c_str(), header.fileNameLen, MAX_FILE_NAME_LEN);
                session->active.store(false);
                break;
            }

            std::string fileName(header.fileNameLen, '\0');
            int r = recvAll(sock, &fileName[0], header.fileNameLen);
            if (r <= 0) {
                if (r == 0) {
                    LOG_INF("%s client disconnected while reading filename", statusPrefix.c_str());
                } else {
                    LOG_ERR("%s recv filename timeout — protocol desync, closing", statusPrefix.c_str());
                }
                session->active.store(false);
                break;
            }

            // 剥路径成分防路径遍历
            std::string safeName = sanitizeFileName(fileName);
            LOG_INF("%s TransferEngine incoming request: %s (%llu bytes)",
                statusPrefix.c_str(), safeName.c_str(), (unsigned long long)header.fileSize);

            // 按 event 码区分 push/pull（fileSize 可能为 0）
            if (header.event == FT_EVT_REQUEST_PULL) {
                // 仅允许取 m_savePath 下的普通文件
                std::string filePath = normalizeDir(savePath()) + safeName;

                // 正被其他会话写入时拒绝，避免发出半截文件
                if (m_sessionMgr.isReceivingPath(filePath)) {
                    LOG_WRN("%s pull request rejected: %s is still being received",
                        statusPrefix.c_str(), safeName.c_str());
                    FileHeader busy{ };
                    fillHeader(busy, CMD_RESPONSE);
                    if (sendHeader(sock, busy) < 0) {
                        LOG_ERR("%s sendHeader(pull busy) failed — closing", statusPrefix.c_str());
                        session->active.store(false);
                    }
                    break;
                }

                FileHeader resp{ };
                fillHeader(resp, CMD_RESPONSE);
                struct stat st {};
                if (stat(filePath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
                    LOG_WRN("%s pull request rejected: %s not found (fd=%d)",
                        statusPrefix.c_str(), filePath.c_str(), sock);
                    if (sendHeader(sock, resp) < 0) {
                        LOG_ERR("%s sendHeader(pull reject) failed — closing", statusPrefix.c_str());
                        session->active.store(false);
                    }
                    break;
                }

                resp.event = RESP_ACCEPT;
                resp.fileSize = st.st_size;
                if (sendHeader(sock, resp) < 0) {
                    LOG_ERR("%s sendHeader(pull accept) failed — closing", statusPrefix.c_str());
                    session->active.store(false);
                    break;
                }

                LOG_INF("%s serving pull request: %s (%llu bytes)",
                    statusPrefix.c_str(), filePath.c_str(), (unsigned long long)st.st_size);
                // 代发不响应对端取消，runFlag 用 session->active
                sendSliceData(sock, filePath, st.st_size, session->active, nullptr);
                break;
            }

            if (session->recvFile.is_open()) {
                session->recvFile.close();
            }
            session->currentFilePath.clear();
            lastProgressPct = -1;
            session->pendingFileName = safeName;
            session->pendingFileSize = header.fileSize;
            session->transSize = 0;
            lastLoggedPct = -1;  // 新文件重新计步
            lastSpeedTime = std::chrono::steady_clock::now();
            lastSpeedBytes = 0;

            FileHeader response{ };
            fillHeader(response, CMD_RESPONSE);
            response.fileSize = header.fileSize;
            if (sendHeader(sock, response) < 0) {
                LOG_ERR("%s sendHeader(response) failed — closing", statusPrefix.c_str());
                session->active.store(false);
                break;
            }

            if (m_progressCallback) {
                m_progressCallback(0, header.fileSize, statusPrefix + "Receiving: " + safeName,
                    FT_EVT_RECEIVE_START);
            }
            break;
        }
        case CMD_DATA: {
            // 校验长度，防伪造分配
            if (header.chunkSize == 0 || header.chunkSize > MAX_CHUNK_SIZE
                || header.currentChunk >= header.chunkCount
                || header.fileSize != session->pendingFileSize
                || session->pendingFileName.empty()) {
                LOG_ERR("%s invalid chunk meta: chunk %u/%u size=%u fileSize=%llu — closing",
                    statusPrefix.c_str(), header.currentChunk, header.chunkCount,
                    header.chunkSize, (unsigned long long)header.fileSize);
                session->active.store(false);
                break;
            }

            uint64_t offset = (uint64_t)header.currentChunk * header.chunkSize;
            // offset 不符即协议错位，判死防写坏文件
            if (offset != session->transSize) {
                LOG_ERR("%s chunk out of order before open: chunk %u offset=%llu but received %llu — closing",
                    statusPrefix.c_str(), header.currentChunk,
                    (unsigned long long)offset, (unsigned long long)session->transSize);
                session->active.store(false);
                break;
            }

            if (header.currentChunk == 0 && session->recvFile.is_open()) {
                session->recvFile.close();
                session->currentFilePath.clear();
            }

            if (!session->recvFile.is_open()) {
                std::string filePath = uniqueSavePath(savePath(), session->pendingFileName);
                if (filePath.empty()) {
                    LOG_ERR("%s too many conflicting files for \"%s\" — closing session",
                        statusPrefix.c_str(), session->pendingFileName.c_str());
                    session->active.store(false);
                    break;
                }
                // 先记路径再打开，供并发拉取识别占用
                session->currentFilePath = filePath;

                // 256KB filebuf，避免分片被切成多次写盘
                if (session->fileBuf.empty()) {
                    session->fileBuf.resize(256 * 1024);
                    session->recvFile.rdbuf()->pubsetbuf(session->fileBuf.data(),
                        static_cast<std::streamsize>(session->fileBuf.size()));
                }
                session->recvFile.open(filePath, std::ios::binary | std::ios::trunc);
                if (!session->recvFile.is_open()) {
                    // 未读数据会被当成下一个头，须关闭会话
                    LOG_ERR("%s failed to open file %s — closing session",
                        statusPrefix.c_str(), filePath.c_str());
                    session->currentFilePath.clear();
                    session->active.store(false);
                    break;
                }
                LOG_INF("%s receiving: %s", statusPrefix.c_str(), filePath.c_str());
            }

            // 按剩余字节算片大小，防止越界
            uint64_t remain = (header.fileSize > offset) ? (header.fileSize - offset) : 0;
            uint32_t dataSize = (remain > header.chunkSize) ? header.chunkSize : (uint32_t)remain;

            if (dataSize > 0) {
                if (session->chunkBuf.size() < dataSize) {
                    session->chunkBuf.resize(dataSize);
                }
                int r = recvAll(sock, session->chunkBuf.data(), dataSize);
                if (r <= 0) {
                    if (r == 0) {
                        LOG_INF("%s client disconnected while receiving data (chunk %u/%u)",
                            statusPrefix.c_str(), header.currentChunk, header.chunkCount);
                    } else {
                        LOG_ERR("%s recv data failed", statusPrefix.c_str());
                    }
                    if (session->recvFile.is_open()) session->recvFile.close();
                    session->active.store(false);
                    break;
                }

                session->recvFile.write(session->chunkBuf.data(), r);
                if (!session->recvFile.good()) {
                    // 写盘失败须中止，避免坏文件标成功
                    LOG_ERR("%s file write failed (disk full?) — closing", statusPrefix.c_str());
                    session->recvFile.close();
                    session->active.store(false);
                    break;
                }
                // CRC 不符：删半截文件并中止
                uint32_t expectCrc = getChunkCrc(header);
                if (expectCrc != 0) {
                    uint32_t actualCrc = crc32Update(0, session->chunkBuf.data(),
                                                     static_cast<size_t>(r));
                    if (actualCrc != expectCrc) {
                        LOG_ERR("%s chunk %u/%u CRC mismatch (expect=%08x actual=%08x) — aborting",
                            statusPrefix.c_str(), header.currentChunk, header.chunkCount,
                            expectCrc, actualCrc);
                        if (session->recvFile.is_open()) {
                            session->recvFile.close();
                        }
                        if (!session->currentFilePath.empty()) {
                            remove(session->currentFilePath.c_str());
                        }
                        session->currentFilePath.clear();
                        if (m_progressCallback) {
                            m_progressCallback(session->transSize.load(), header.fileSize,
                                statusPrefix + "Data corrupted (CRC mismatch)",
                                FT_EVT_TRANSFER_CANCELLED);
                        }
                        session->active.store(false);
                        break;
                    }
                }
                // C++17 没有 atomic 的 operator+=，用 fetch_add
                session->transSize.fetch_add(r, std::memory_order_relaxed);

                // 按 1% 步进打日志，避免刷屏
                if (header.fileSize > 0) {
                    int pct = (int)(session->transSize * 100 / header.fileSize);
                    if (pct != lastLoggedPct) {
                        auto now = std::chrono::steady_clock::now();
                        double sec = std::chrono::duration<double>(now - lastSpeedTime).count();
                        double mbps = sec > 0.001
                            ? (double)(session->transSize - lastSpeedBytes)
                            / sec / (1024.0 * 1024.0)
                            : 0.0;
                        char rate[32];
                        snprintf(rate, sizeof(rate), "%.1f MB/s", mbps);
                        LOG_INF("%s receiving: %d%% (%llu/%llu bytes, %s)",
                            statusPrefix.c_str(), pct,
                            (unsigned long long)session->transSize,
                            (unsigned long long)header.fileSize,
                            rate);
                        lastLoggedPct = pct;
                        lastSpeedTime = now;
                        lastSpeedBytes = session->transSize;
                    }
                }
            }

            if (m_progressCallback && session->transSize > 0) {
                int pct = header.fileSize > 0
                    ? (int)(session->transSize * 100 / header.fileSize) : 100;
                if (pct != lastProgressPct || session->transSize == header.fileSize) {
                    lastProgressPct = pct;
                    m_progressCallback(session->transSize, header.fileSize,
                        statusPrefix + "Receiving...", FT_EVT_NONE);
                }
            }
            break;
        }
        case CMD_COMPLETE: {
            // 未收满按取消处理（中止也会发 COMPLETE）
            const bool sizeOk = header.transSize == header.fileSize
                && session->transSize == header.fileSize;
            if (!sizeOk) {
                LOG_ERR("%s COMPLETE size mismatch: sender %llu / received %llu / file %llu "
                    "— treating as cancelled",
                    statusPrefix.c_str(), (unsigned long long)header.transSize,
                    (unsigned long long)session->transSize,
                    (unsigned long long)header.fileSize);
                if (session->recvFile.is_open()) {
                    session->recvFile.close();
                }
                struct stat pst { };
                if (!session->currentFilePath.empty() &&
                    stat(session->currentFilePath.c_str(), &pst) == 0 && S_ISREG(pst.st_mode)) {
                    recordCancelledPartial(session->pendingFileName, session->currentFilePath);
                }
                if (m_progressCallback) {
                    m_progressCallback(session->transSize, header.fileSize,
                        statusPrefix + "Transfer cancelled", FT_EVT_TRANSFER_CANCELLED);
                }
                session->currentFilePath.clear();
                break;
            }

            LOG_INF("%s TransferEngine complete: %llu bytes",
                statusPrefix.c_str(), (unsigned long long)header.transSize);

            if (session->recvFile.is_open()) {
                session->recvFile.close();
            }

            if (m_progressCallback) {
                // "|" 后带真实落盘路径
                std::string status = statusPrefix + "Transfer complete!";
                if (!session->currentFilePath.empty()) {
                    status += "|" + session->currentFilePath;
                }
                m_progressCallback(header.fileSize, header.fileSize, status, FT_EVT_TRANSFER_COMPLETE);
            }
            session->currentFilePath.clear();
            break;
        }
        case CMD_CANCEL: {
            LOG_INF("%s TransferEngine cancelled", statusPrefix.c_str());

            if (session->recvFile.is_open()) {
                session->recvFile.close();
            }

            // 记录半截文件，等待对端 CMD_DELETE 精确删除
            recordCancelledPartial(session->pendingFileName, session->currentFilePath);

            if (m_progressCallback) {
                // 上报已收字节数，传 0 会让进度条回退
                m_progressCallback(session->transSize, header.fileSize,
                    statusPrefix + "Transfer cancelled", FT_EVT_TRANSFER_CANCELLED);
            }
            break;
        }
        case CMD_DELETE: {
            if (header.fileNameLen == 0 || header.fileNameLen > MAX_FILE_NAME_LEN) {
                LOG_ERR("%s invalid fileNameLen=%u (max %u) — closing",
                    statusPrefix.c_str(), header.fileNameLen, MAX_FILE_NAME_LEN);
                session->active.store(false);
                break;
            }
            std::string fileName(header.fileNameLen, '\0');
            int r = recvAll(sock, &fileName[0], header.fileNameLen);
            if (r <= 0) {
                LOG_ERR("%s recv filename timeout — protocol desync, closing", statusPrefix.c_str());
                session->active.store(false);
                break;
            }
            std::string safeName = sanitizeFileName(fileName);

            // 只删已记录的半截路径
            std::string partial;
            {
                std::lock_guard<std::mutex> lock(m_partialMutex);
                auto it = m_cancelledPartials.find(safeName);
                if (it != m_cancelledPartials.end()) {
                    partial = it->second;
                    m_cancelledPartials.erase(it);
                }
            }
            struct stat st { };
            if (partial.empty() || stat(partial.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
                LOG_WRN("%s delete request: no partial file recorded for \"%s\"",
                    statusPrefix.c_str(), safeName.c_str());
                break;
            }
            if (remove(partial.c_str()) != 0) {
                LOG_ERR("%s remove(%s) failed: %s",
                    statusPrefix.c_str(), partial.c_str(), strerror(errno));
                break;
            }
            LOG_INF("%s deleted partial file: %s (%llu bytes)",
                statusPrefix.c_str(), partial.c_str(), (unsigned long long)st.st_size);
            if (m_progressCallback) {
                m_progressCallback(0, 0, statusPrefix + "Partial deleted: " + safeName,
                    FT_EVT_NONE);
            }
            break;
        }
        case CMD_RESPONSE:
            // 服务端不应收到 CMD_RESPONSE：协议违规
            LOG_WRN("%s unexpected CMD_RESPONSE (server does not request files)", statusPrefix.c_str());
            break;
        default:
            LOG_WRN("%s unknown command 0x%04x", statusPrefix.c_str(), header.cmd);
            break;
        }
    }

    LOG_INF("%s clientHandler EXIT — cleaning up fd=%d (active=%d, running=%d)",
        statusPrefix.c_str(), sock, (int)session->active.load(), (int)m_serverRunning.load());

    if (session->recvFile.is_open()) {
        session->recvFile.close();
    }
    close(sock);
    m_sessionMgr.removeSession(sock);

    if (m_progressCallback) {
        m_progressCallback(0, 0, "Client disconnected: " + clientIp + ":" + std::to_string(clientPort),
            FT_EVT_SESSION_CLOSED);
    }
}

int TransferEngine::sendHeader(int sock, const FileHeader& header)
{
    // 线上网络序，header 保持主机序
    FileHeader net = header;
    headerToNet(net);
    return sendHeader(sock, &net, sizeof(net));
}

int TransferEngine::sendHeader(int sock, const void* data, size_t len)
{
    std::lock_guard<std::mutex> lock(m_sendMutex);
    if (sendAll(sock, data, len) < 0) {
        LOG_ERR("sendAll() failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

int TransferEngine::recvHeader(int sock, FileHeader& header)
{
    int ret = recvAll(sock, &header, sizeof(header));
    if (ret > 0) {
        headerToHost(header);
        return 0;
    }
    return -1;
}

int TransferEngine::sendSliceData(int sock, const std::string& filePath, uint64_t fileSize,
    const std::atomic<bool>& runFlag, std::shared_ptr<std::atomic<bool>> cancelFlag)
{
    std::ifstream file(filePath, std::ios::binary);
    if (!file.is_open()) {
        LOG_ERR("ifstream::open() failed: %s", filePath.c_str());
        return -1;
    }

    uint32_t chunkSize = MAX_CHUNK_SIZE;
    if (fileSize > (uint64_t)0xFFFFFFFFull * chunkSize) {
        LOG_ERR("sendSliceData: file too large (%llu bytes)", (unsigned long long)fileSize);
        return -1;
    }
    // 空文件也发一个分片
    uint32_t chunkCount = (fileSize == 0) ? 1
        : (uint32_t)((fileSize + chunkSize - 1) / chunkSize);
    uint64_t totalSent = 0;
    int lastPct = -1;
    auto lastSpeedTime = std::chrono::steady_clock::now();
    uint64_t lastSpeedBytes = 0;
    bool cancelled = false;
    int ret = 0;
    constexpr size_t kHdrSize = sizeof(FileHeader);
    std::vector<char> buffer(kHdrSize + (fileSize > 0 ? chunkSize : 0));

    for (uint32_t i = 0; i < chunkCount && runFlag.load(); ++i) {
        // 取消在分片边界生效，发 CMD_CANCEL 通知对端
        if (cancelFlag && cancelFlag->exchange(false)) {
            cancelled = true;
            break;
        }

        FileHeader header{ };
        fillHeader(header, CMD_DATA);
        header.fileSize = fileSize;
        header.chunkSize = chunkSize;
        header.chunkCount = chunkCount;
        header.currentChunk = i;
        header.transSize = totalSent;

        // 按剩余字节算片大小；空文件只发头
        std::streamsize bytesRead = 0;
        char* dataPtr = buffer.data() + kHdrSize;
        if (fileSize > 0) {
            uint64_t remain = fileSize - (uint64_t)i * chunkSize;
            uint32_t dataSize = (remain > chunkSize) ? chunkSize : (uint32_t)remain;
            file.read(dataPtr, dataSize);
            bytesRead = file.gcount();
            if ((uint64_t)bytesRead < dataSize) {
                // 读盘短读：不能当成功发出
                LOG_ERR("short read at chunk %u/%u (%lld/%u bytes)",
                    i, chunkCount, (long long)bytesRead, dataSize);
                ret = -4;
                break;
            }
        }

        // 每片带 CRC32，接收端落盘前校验
        setChunkCrc(header, bytesRead > 0
            ? crc32Update(0, dataPtr, static_cast<size_t>(bytesRead)) : 0);

        // 头+数据一次 sendAll，临界区防 CMD_CANCEL 交织
        headerToNet(header);
        memcpy(buffer.data(), &header, kHdrSize);
        {
            std::lock_guard<std::mutex> lock(m_sendMutex);
            if (sendAll(sock, buffer.data(),
                        kHdrSize + static_cast<size_t>(bytesRead)) < 0) {
                LOG_ERR("sendAll() failed at chunk %u/%u", i, chunkCount);
                ret = -3;
                break;
            }
        }

        totalSent += bytesRead;

        if (m_progressCallback) {
            int pct = fileSize > 0 ? (int)(totalSent * 100 / fileSize) : 100;
            if (pct != lastPct) {
                auto now = std::chrono::steady_clock::now();
                double sec = std::chrono::duration<double>(now - lastSpeedTime).count();
                double mbps = sec > 0.001
                    ? (double)(totalSent - lastSpeedBytes) / sec / (1024.0 * 1024.0)
                    : 0.0;
                char rate[32];
                snprintf(rate, sizeof(rate), "%.1f MB/s", mbps);
                LOG_INF("sentSliceData: %d%% (%llu/%llu bytes, %s)",
                    pct, (unsigned long long)totalSent, (unsigned long long)fileSize, rate);
                m_progressCallback(totalSent, fileSize, "Sending...", FT_EVT_NONE);
                lastPct = pct;
                lastSpeedTime = now;
                lastSpeedBytes = totalSent;
            }
        }
    }

    file.close();

    if (cancelled) {
        FileHeader cancel{ };
        fillHeader(cancel, CMD_CANCEL);
        cancel.fileSize = fileSize;
        cancel.transSize = totalSent;
        cancel.event = FT_EVT_TRANSFER_CANCELLED;
        sendHeader(sock, cancel);  // 尽力而为，对端可能已离线
        if (m_progressCallback) {
            m_progressCallback(totalSent, fileSize, "Send cancelled", FT_EVT_TRANSFER_CANCELLED);
        }
        LOG_INF("sendSliceData: cancelled at %llu/%llu bytes",
            (unsigned long long)totalSent, (unsigned long long)fileSize);
        return -2;
    }
    if (ret < 0) return ret;  // 发送失败不发 COMPLETE

    // 未发满改发 CMD_CANCEL
    if (totalSent < (uint64_t)fileSize) {
        FileHeader cancel{ };
        fillHeader(cancel, CMD_CANCEL);
        cancel.fileSize = fileSize;
        cancel.transSize = totalSent;
        cancel.event = FT_EVT_TRANSFER_CANCELLED;
        sendHeader(sock, cancel);  // 尽力而为，对端可能已离线
        if (m_progressCallback) {
            m_progressCallback(totalSent, fileSize, "Send cancelled", FT_EVT_TRANSFER_CANCELLED);
        }
        LOG_ERR("sendSliceData: aborted at %llu/%llu (connection closed mid-transfer)",
            (unsigned long long)totalSent, (unsigned long long)fileSize);
        return -2;
    }

    FileHeader complete{ };
    fillHeader(complete, CMD_COMPLETE);
    complete.fileSize = fileSize;
    complete.transSize = totalSent;
    complete.event = FT_EVT_TRANSFER_COMPLETE;
    if (sendHeader(sock, complete) < 0) {
        LOG_ERR("sendHeader(COMPLETE) failed: %s", strerror(errno));
    }

    if (m_progressCallback) {
        m_progressCallback(totalSent, fileSize, "Send complete!", FT_EVT_TRANSFER_COMPLETE);
    }

    LOG_INF("TransferEngine sent complete: %llu bytes", (unsigned long long)totalSent);
    return 0;
}

int TransferEngine::postLocalFile(const std::string& filePath)
{
    if (!m_connected.load()) {
        LOG_ERR("not connected");
        return -1;
    }

    struct stat st {};
    if (stat(filePath.c_str(), &st) != 0) {
        LOG_ERR("stat() failed: %s", strerror(errno));
        return -2;
    }

    uint64_t fileSize = st.st_size;
    if (fileSize > (uint64_t)0xFFFFFFFFull * MAX_CHUNK_SIZE) {
        LOG_ERR("postLocalFile: file too large (%llu bytes)", (unsigned long long)fileSize);
        return -8;
    }

    size_t pos = filePath.find_last_of("/\\");
    std::string fileName = (pos != std::string::npos) ? filePath.substr(pos + 1) : filePath;
    if (fileName.size() > MAX_FILE_NAME_LEN) {
        // 超长文件名对端会断连，提前拒绝
        LOG_ERR("postLocalFile: file name too long (%zu > %d)", fileName.size(), MAX_FILE_NAME_LEN);
        return -7;
    }
    LOG_INF("postLocalFile: [%s] size=%llu bytes", fileName.c_str(), (unsigned long long)fileSize);
    auto cancelFlag = beginTransfer();

    // 持锁按序发出，防服务端解析错位
    FileHeader header{ };
    fillHeader(header, CMD_REQUEST);
    header.fileNameLen = (uint32_t)fileName.size();
    header.fileSize = fileSize;
    header.chunkSize = MAX_CHUNK_SIZE;
    header.chunkCount = (uint32_t)((fileSize + MAX_CHUNK_SIZE - 1) / MAX_CHUNK_SIZE);

    FileHeader netHeader = header;
    headerToNet(netHeader);
    {
        std::lock_guard<std::mutex> lock(m_sendMutex);
        if (sendAll(m_clientSock, &netHeader, sizeof(netHeader)) < 0) {
            LOG_ERR("sendAll(header) failed: %s", strerror(errno));
            disconnect();  // 协议流已错位，断开重连
            return -5;
        }
        if (sendAll(m_clientSock, fileName.c_str(), fileName.size()) < 0) {
            LOG_ERR("sendAll(filename) failed: %s", strerror(errno));
            disconnect();
            return -6;
        }
    }

    FileHeader response{ };
    if (recvHeader(m_clientSock, response) < 0 || response.cmd != CMD_RESPONSE) {
        LOG_ERR("recvHeader() failed: no response from server");
        disconnect();
        return -3;
    }

    if (m_progressCallback) {
        m_progressCallback(0, fileSize, "Transfer accepted", FT_EVT_NONE);
    }

    return sendSliceData(m_clientSock, filePath, fileSize, m_connected, cancelFlag);
}

int TransferEngine::requestFile(const std::string& ip, unsigned short port, const std::string& fileName)
{
    if (fileName.empty()) {
        LOG_ERR("requestFile: empty fileName");
        return -1;
    }
    if (fileName.size() > MAX_FILE_NAME_LEN) {
        LOG_ERR("requestFile: file name too long (%zu > %d)", fileName.size(), MAX_FILE_NAME_LEN);
        return -6;
    }
    auto cancelFlag = beginTransfer();

    int ret = connectToServer(ip, port);
    if (ret < 0) {
        return ret;
    }

    // FT_EVT_REQUEST_PULL 标识拉取，fileSize=0
    FileHeader header{ };
    fillHeader(header, CMD_REQUEST);
    header.event = FT_EVT_REQUEST_PULL;
    header.fileNameLen = (uint32_t)fileName.size();

    FileHeader netHeader = header;
    headerToNet(netHeader);
    {
        std::lock_guard<std::mutex> lock(m_sendMutex);
        if (sendAll(m_clientSock, &netHeader, sizeof(netHeader)) < 0) {
            LOG_ERR("sendAll(header) failed: %s", strerror(errno));
            disconnect();  // 协议流已错位，断开重连
            return -2;
        }
        if (sendAll(m_clientSock, fileName.c_str(), fileName.size()) < 0) {
            LOG_ERR("sendAll(filename) failed: %s", strerror(errno));
            disconnect();
            return -3;
        }
    }

    FileHeader response{ };
    if (recvHeader(m_clientSock, response) < 0 || response.cmd != CMD_RESPONSE) {
        LOG_ERR("recvHeader() failed: no response from server");
        disconnect();
        return -4;
    }
    // RESP_ACCEPT 标记接受；无标记且 fileSize=0 视为拒绝
    if (response.event != RESP_ACCEPT && response.fileSize == 0) {
        LOG_ERR("pull request rejected by server: %s (not found or not a regular file)",
            fileName.c_str());
        return -5;
    }

    if (m_progressCallback) {
        m_progressCallback(0, response.fileSize, "Pulling: " + fileName, FT_EVT_RECEIVE_START);
    }

    return receivePullData(m_clientSock, fileName, response.fileSize, cancelFlag);
}

// 拉取接收循环，分片语义与服务端一致
int TransferEngine::receivePullData(int sock, const std::string& fileName, uint64_t fileSize,
    std::shared_ptr<std::atomic<bool>> cancelFlag)
{
    std::string filePath = uniqueSavePath(savePath(), fileName);
    if (filePath.empty()) {
        LOG_ERR("receivePullData: too many conflicting files for \"%s\"", fileName.c_str());
        return -1;
    }

    // 256KB filebuf，须在 open 前设置
    std::vector<char> outBuf(256 * 1024);
    std::ofstream out;
    out.rdbuf()->pubsetbuf(outBuf.data(),
        static_cast<std::streamsize>(outBuf.size()));
    out.open(filePath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        LOG_ERR("receivePullData: failed to open file %s", filePath.c_str());
        return -1;
    }
    LOG_INF("receivePullData: saving to %s", filePath.c_str());

    uint64_t received = 0;
    int lastPct = -1;
    int lastProgressPct = -1;
    auto lastSpeedTime = std::chrono::steady_clock::now();
    uint64_t lastSpeedBytes = 0;
    std::vector<char> buf;
    bool sawComplete = false;

    while (m_connected.load()) {
        // 本端取消：停止落盘，连接保持
        if (cancelFlag && cancelFlag->exchange(false)) {
            out.close();
            if (m_progressCallback) {
                m_progressCallback(received, fileSize, "Pull cancelled", FT_EVT_TRANSFER_CANCELLED);
            }
            LOG_INF("receivePullData: cancelled at %llu/%llu bytes",
                (unsigned long long)received, (unsigned long long)fileSize);
            return -8;
        }

        FileHeader header{ };
        int ret = recvAll(sock, &header, sizeof(header));
        if (ret <= 0) {
            LOG_WRN("receivePullData: recv header failed (ret=%d) — aborting", ret);
            out.close();
            return -2;
        }
        headerToHost(header);

        if (memcmp(header.magic, kProtocolMagic, sizeof(kProtocolMagic)) != 0) {
            LOG_ERR("receivePullData: invalid magic 0x%08x — aborting",
                *reinterpret_cast<uint32_t*>(header.magic));
            out.close();
            return -3;
        }

        if (header.cmd == CMD_COMPLETE) {
            sawComplete = true;
            break;
        }
        if (header.cmd == CMD_CANCEL) {
            out.close();
            if (m_progressCallback) {
                m_progressCallback(received, fileSize, "Pull cancelled by peer",
                    FT_EVT_TRANSFER_CANCELLED);
            }
            LOG_INF("receivePullData: cancelled by peer at %llu/%llu bytes",
                (unsigned long long)received, (unsigned long long)fileSize);
            return -8;
        }
        if (header.cmd != CMD_DATA) {
            LOG_ERR("receivePullData: unexpected cmd %u — aborting", header.cmd);
            out.close();
            return -3;
        }
        if (header.chunkSize == 0 || header.chunkSize > MAX_CHUNK_SIZE
            || header.currentChunk >= header.chunkCount
            || header.fileSize != fileSize) {
            LOG_ERR("receivePullData: invalid chunk meta: chunk %u/%u size=%u fileSize=%llu",
                header.currentChunk, header.chunkCount, header.chunkSize,
                (unsigned long long)header.fileSize);
            out.close();
            return -4;
        }

        uint64_t offset = (uint64_t)header.currentChunk * header.chunkSize;
        if (offset != received) {
            LOG_ERR("receivePullData: chunk out of order: chunk %u offset=%llu but received %llu",
                header.currentChunk, (unsigned long long)offset, (unsigned long long)received);
            out.close();
            return -5;
        }

        uint64_t remain = (fileSize > offset) ? (fileSize - offset) : 0;
        uint32_t dataSize = (remain > header.chunkSize) ? header.chunkSize : (uint32_t)remain;
        if (dataSize == 0) {
            continue;
        }

        if (buf.size() < dataSize) {
            buf.resize(dataSize);
        }
        int r = recvAll(sock, buf.data(), dataSize);
        if (r <= 0) {
            LOG_ERR("receivePullData: recv data failed (ret=%d)", r);
            out.close();
            return -6;
        }
        out.write(buf.data(), r);
        if (!out.good()) {
            LOG_ERR("receivePullData: file write failed (disk full?) — aborting");
            out.close();
            return -7;
        }
        // CRC 不符：删半截文件并报错
        uint32_t expectCrc = getChunkCrc(header);
        if (expectCrc != 0) {
            uint32_t actualCrc = crc32Update(0, buf.data(), static_cast<size_t>(r));
            if (actualCrc != expectCrc) {
                LOG_ERR("receivePullData: chunk %u/%u CRC mismatch (expect=%08x actual=%08x)",
                    header.currentChunk, header.chunkCount, expectCrc, actualCrc);
                out.close();
                remove(filePath.c_str());
                if (m_progressCallback) {
                    m_progressCallback(received, fileSize,
                        "Data corrupted (CRC mismatch)", FT_EVT_TRANSFER_CANCELLED);
                }
                return -10;
            }
        }
        received += r;

        int pct = fileSize > 0 ? (int)(received * 100 / fileSize) : 100;
        if (m_progressCallback && (pct != lastProgressPct || received == fileSize)) {
            lastProgressPct = pct;
            m_progressCallback(received, fileSize, "Pulling: " + fileName, FT_EVT_NONE);
        }
        if (pct != lastPct) {
            auto now = std::chrono::steady_clock::now();
            double sec = std::chrono::duration<double>(now - lastSpeedTime).count();
            double mbps = sec > 0.001
                ? (double)(received - lastSpeedBytes) / sec / (1024.0 * 1024.0) : 0.0;
            char rate[32];
            snprintf(rate, sizeof(rate), "%.1f MB/s", mbps);
            LOG_INF("receivePullData: %d%% (%llu/%llu bytes, %s)",
                pct, (unsigned long long)received, (unsigned long long)fileSize, rate);
            lastPct = pct;
            lastSpeedTime = now;
            lastSpeedBytes = received;
        }
    }

    out.close();

    // 断连也会退出循环，未收全不能当成功
    if (!sawComplete || received != fileSize) {
        LOG_ERR("receivePullData: incomplete (%llu/%llu bytes, complete=%d) — removing partial %s",
            (unsigned long long)received, (unsigned long long)fileSize,
            (int)sawComplete, filePath.c_str());
        remove(filePath.c_str());
        return -9;
    }

    if (m_progressCallback) {
        m_progressCallback(fileSize, fileSize, "Pull complete!|" + filePath, FT_EVT_TRANSFER_COMPLETE);
    }
    LOG_INF("receivePullData: complete: %llu bytes -> %s",
        (unsigned long long)received, filePath.c_str());
    return 0;
}

