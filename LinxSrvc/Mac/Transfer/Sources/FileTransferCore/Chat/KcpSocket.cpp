#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>
#include "KcpSocket.h"
#ifndef LOG_TAG
#define LOG_TAG "KcpSocket"
#endif
#include <cerrno>
#include "ChatLogging.h"


/** KCP's millisecond clock: the time base for ikcp_update */
static inline unsigned int kcpClockMs()
{
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    return (unsigned int)((long long)tv.tv_sec * 1000 + tv.tv_usec / 1000);
}

static inline void kcpSleepMs(unsigned long ms)
{
    // nanosleep instead of obsolete usleep (CWE-676)
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

/** ikcp output: send via the peer's UDP socket (user carries socket + destination) */
static int udpOutput(const char* buff, int len, ikcpcb* kcp, void* user)
{
    (void)kcp;
    if (user == nullptr || buff == nullptr || len <= 0) {
        return -1;
    }
    auto* peer = (KcpPeer*)user;
    if (peer->sockfd <= 0) {
        return -1;
    }
    ssize_t n = ::sendto(peer->sockfd, buff, (size_t)len, 0,
                         (struct sockaddr*)&peer->addr, sizeof(struct sockaddr_in));
    if (n >= 0) {
        return (int)n;
    }
    LOGI("udpOutput sendto fail: %zd (%s)\n", n, strerror(errno));
    return -1;
}

/** Create one KCP session: output's user is this peer, so sendto knows where to send */
static void setupKcp(KcpPeer* peer, IUINT32 conv)
{
    ikcpcb* kcp = ikcp_create(conv, (void*)peer);
    kcp->output = udpOutput;
    // LAN: low latency, fast retransmit, no congestion control (no internet bottleneck)
    ikcp_nodelay(kcp, 1, 10, 2, 1);
    // Window 128: enough room for retransmits
    ikcp_wndsize(kcp, 128, 128);
    peer->kcp = kcp;
}

/** Key by address + conv: a restarted peer reuses the address but gets a new conv */
static std::string peerKey(const struct sockaddr_in& addr, IUINT32 conv)
{
    char ip[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));
    char key[64];
    snprintf(key, sizeof(key), "%s:%u:%08x", ip, (unsigned)ntohs(addr.sin_port),
             (unsigned int)conv);
    return std::string(key);
}

static std::string peerAddrText(const struct sockaddr_in& addr)
{
    char ip[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));
    return std::string(ip) + ":" + std::to_string(ntohs(addr.sin_port));
}

KcpSocket::KcpSocket()
    : m_running(false), m_recvCb(nullptr), m_recvUser(nullptr)
{
}

KcpSocket::~KcpSocket()
{
    stop();
    destroy();
}

int KcpSocket::init(int port)
{
    m_port = port;

    // New conv per init(): a restarted peer reuses ids, so its packets must not land
    // in an old session for the same address
    m_conv = (IUINT32)(kcpClockMs() ^ ((IUINT32)::getpid() << 16) ^ (IUINT32)::rand());
    if (m_conv == 0) {
        m_conv = 1;
    }

    m_sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (m_sockfd < 0) {
        LOGE("socket fail: %s\n", strerror(errno));
        return -2;
    }

    // SO_REUSEADDR lets a restart bind again right after TIME_WAIT / stale binds
    int reuse = 1;
    setsockopt(m_sockfd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in local {};
    local.sin_family = AF_INET;
    local.sin_port = htons((uint16_t)m_port);
    // Bind 0.0.0.0 so other machines on the LAN can reach us
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(m_sockfd, (struct sockaddr*)&local, sizeof(local)) < 0) {
        LOGE("bind %d fail: %s\n", port, strerror(errno));
        ::close(m_sockfd);
        m_sockfd = 0;
        return -3;
    }

    LOGI("KCP server init(%d) port: %d (0.0.0.0, LAN reachable)\n", m_sockfd, m_port);
    m_running = true;
    return 0;
}

void KcpSocket::setRecvCallback(KcpRecvCallback cb, void* user)
{
    m_recvCb = cb;
    m_recvUser = user;
}

void KcpSocket::notifyRecv(const char* data, int len, const char* peerIp, int peerPort)
{
    if (m_recvCb != nullptr && data != nullptr && len > 0) {
        m_recvCb(data, len, peerIp, peerPort, m_recvUser);
    }
}

int KcpSocket::sendMsgTo(const char* ip, int port, const char* data, int len)
{
    if (!m_running || data == nullptr || len <= 0 || ip == nullptr || port <= 0) {
        return -1;
    }
    std::lock_guard<std::mutex> lock(m_lock);
    KcpPeer* peer = findOrCreatePeerByAddrLocked(ip, port);
    if (peer == nullptr || peer->kcp == nullptr) {
        return -2;
    }
    // Sending also counts as traffic: keeps the session alive and rcv_nxt in sync
    peer->lastActiveMs = kcpClockMs();
    int ret = ikcp_send(peer->kcp, data, len);
    if (ret < 0) {
        LOGE("sendMsgTo %s:%d ikcp_send fail: %d\n", ip, port, ret);
    }
    return ret;
}

void KcpSocket::startServer()
{
    if (!m_running) {
        LOGE("you should init at first\n");
        return;
    }
    runLoop();
}

KcpPeer* KcpSocket::findOrCreatePeerLocked(const struct sockaddr_in& from, IUINT32 conv)
{
    std::string key = peerKey(from, conv);
    auto it = m_peers.find(key);
    if (it != m_peers.end()) {
        it->second->lastActiveMs = kcpClockMs();
        return it->second;
    }
    auto* peer = new KcpPeer();
    peer->sockfd = m_sockfd;
    peer->addr = from;
    peer->lastActiveMs = kcpClockMs();
    setupKcp(peer, conv);
    // Table full: only mark for eviction; release happens on the run loop
    // (its sole pointer reader) to avoid use-after-free.
    while (m_peers.size() >= KCP_MAX_PEERS) {
        auto oldest = m_peers.begin();
        for (auto it = m_peers.begin(); it != m_peers.end(); ++it) {
            if (it->second->lastActiveMs < oldest->second->lastActiveMs) {
                oldest = it;
            }
        }
        m_evictKeys.push_back(oldest->first);
        break;
    }
    m_peers[key] = peer;
    LOGI("KCP server: new peer %s conv=%08x (total=%zu)\n",
         peerAddrText(from).c_str(), conv, m_peers.size());
    return peer;
}

KcpPeer* KcpSocket::findOrCreatePeerByAddrLocked(const char* ip, int port)
{
    struct sockaddr_in addr;
    bzero(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        LOGE("sendMsgTo: bad address %s\n", ip);
        return nullptr;
    }
    // Reuse a session already created for this address (with the peer's conv):
    // linear scan is cheaper than maintaining a second address→conv table
    for (auto& kv : m_peers) {
        KcpPeer* have = kv.second;
        if (have->addr.sin_addr.s_addr == addr.sin_addr.s_addr
            && have->addr.sin_port == addr.sin_port) {
            have->lastActiveMs = kcpClockMs();
            return have;
        }
    }
    return findOrCreatePeerLocked(addr, m_conv);
}

void KcpSocket::prunePeersLocked(unsigned long nowMs)
{
    for (auto it = m_peers.begin(); it != m_peers.end();) {
        KcpPeer* peer = it->second;
        // Avoid unsigned underflow if the clock wraps or jumps backwards
        if (nowMs >= peer->lastActiveMs
            && nowMs - peer->lastActiveMs > KCP_PEER_TIMEOUT_MS) {
            LOGI("KCP server: peer %s timeout, dropped\n", peerAddrText(peer->addr).c_str());
            ikcp_release(peer->kcp);
            delete peer;
            it = m_peers.erase(it);
        } else {
            ++it;
        }
    }
}

void KcpSocket::releasePeersLocked()
{
    for (auto& kv : m_peers) {
        if (kv.second->kcp != nullptr) {
            ikcp_release(kv.second->kcp);
        }
        delete kv.second;
    }
    m_peers.clear();
}

void KcpSocket::runLoop()
{
    char buffer[KCP_UDP_BUF];
    const int bufferCap = (int)sizeof(buffer);
    int rcvd = 0;
    while (m_running) {
        kcpSleepMs(10);
        unsigned long nowMs = kcpClockMs();

        // 0) Deferred evictions: run here, the sole pointer reader
        {
            std::lock_guard<std::mutex> lock(m_lock);
            for (const std::string& key : m_evictKeys) {
                auto it = m_peers.find(key);
                if (it == m_peers.end()) {
                    continue;  // already pruned by timeout
                }
                LOGI("KCP server: evicting peer %s to cap table\n",
                     peerAddrText(it->second->addr).c_str());
                ikcp_release(it->second->kcp);
                delete it->second;
                m_peers.erase(it);
            }
            m_evictKeys.clear();
        }

        // 1) Drive every session: ikcp_update flushes queued segments onto the wire
        {
            std::lock_guard<std::mutex> lock(m_lock);
            for (auto& kv : m_peers) {
                ikcp_update(kv.second->kcp, nowMs);
            }
        }

        // 2) Feed every raw UDP packet into its session via ikcp_input
        while (m_running) {
            struct sockaddr_in fromAddr = {};
            socklen_t addrLen = sizeof(fromAddr);
            ssize_t n = ::recvfrom(m_sockfd, buffer, bufferCap, MSG_DONTWAIT,
                                   (struct sockaddr*)&fromAddr, &addrLen);
            if (n <= 0) {
                break;
            }
            if (n < KCP_MIN_PACKET) {
                // Too short for a KCP header: skip (ikcp_getconv would read garbage)
                continue;
            }
            KcpPeer* peer = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_lock);
                // conv comes from the packet header: a restarted peer gets a fresh session
                peer = findOrCreatePeerLocked(fromAddr, ikcp_getconv(buffer));
            }
            if (peer == nullptr || peer->kcp == nullptr) {
                break;
            }
            int state;
            {
                std::lock_guard<std::mutex> lock(m_lock);
                state = ikcp_input(peer->kcp, buffer, (int)n);
            }
            if (state < 0) {
                LOGE("ikcp_input fail, state = %d\n", state);
            }
        }

        // 3) Pull whole application messages decoded by ikcp_recv
        std::vector<KcpPeer*> snapshot;
        {
            std::lock_guard<std::mutex> lock(m_lock);
            for (auto& kv : m_peers) {
                snapshot.push_back(kv.second);
            }
        }
        for (KcpPeer* peer : snapshot) {
            while (m_running) {
                // ikcp_recv needs the exact message size; a fixed buffer fails with -2 for >1KB
                std::vector<char> msg;
                int size = 0;
                {
                    std::lock_guard<std::mutex> lock(m_lock);
                    int peek = ikcp_peeksize(peer->kcp);
                    if (peek <= 0) {
                        break;
                    }
                    msg.resize((size_t)peek);
                    size = ikcp_recv(peer->kcp, &msg[0], peek);
                }
                if (size <= 0) {
                    break;
                }
                ++rcvd;
                LOGI("server recv %dB (total=%d) from %s\n",
                     size, rcvd, peerAddrText(peer->addr).c_str());
                handleMessage(peer, &msg[0], size);
            }
        }

        // 4) Drop idle peers so the session table does not grow forever
        // Take a fresh timestamp: step 1 refreshed lastActiveMs this turn
        unsigned long now = kcpClockMs();
        std::lock_guard<std::mutex> lock(m_lock);
        prunePeersLocked(now);
    }
}

void KcpSocket::handleMessage(KcpPeer* peer, const char* data, int size)
{
    if (peer == nullptr || data == nullptr || size <= 0) {
        return;
    }
    char ip[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &peer->addr.sin_addr, ip, sizeof(ip));
    int port = ntohs(peer->addr.sin_port);
    notifyRecv(data, size, ip, port);
}

void KcpSocket::stop()
{
    m_running = false;
}

void KcpSocket::destroy()
{
    {
        std::lock_guard<std::mutex> lock(m_lock);
        releasePeersLocked();
    }
    if (m_sockfd != 0) {
        close(m_sockfd);
        m_sockfd = 0;
    }
}
