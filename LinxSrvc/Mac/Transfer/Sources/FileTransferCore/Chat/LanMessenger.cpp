#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <ctime>
#include <time.h>
#include <sstream>
#include <vector>

#ifndef LOG_TAG
#define LOG_TAG "LanMessenger"
#endif
#include "ChatLogging.h"
#include "message/Message.h"
#include "LanMessenger.h"

#define LAN_ANNOUNCE_INTERVAL_MS 1000
#define LAN_MAX_TEXT 900
#define LAN_RECV_BUF 2048
/** How many received ids to remember for duplicate suppression */
#define LAN_SEEN_CAP 200

/** nanosleep-based sleep (usleep is obsolete: CWE-676) */
static void lanSleepMs(unsigned long ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

namespace {

    /** 2-char wire magic: WA/WR announce-reply, WM/WF message-fragment. */
    /** 3-char wire magic (1st char = type, last 2 = function): WAN/WRP announce-reply, WMS/WFR message-fragment. */
    const char* const kAnnounce = "WAN";
    const char* const kReply = "WRP";
    const char* const kMsgMagic = "WMS";
    const char* const kFragMagic = "WFR";

    /** Without selfId, dedupe falls back to ip */
    const std::string kEmpty;

    std::vector<std::string> split(const std::string& s, char sep, int maxParts)
    {
        std::vector<std::string> out;
        std::string cur;
        for (size_t i = 0; i < s.size(); ++i) {
            char c = s[i];
            if (c == sep && (int)out.size() < maxParts - 1) {
                out.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(c);
            }
        }
        out.push_back(cur);
        return out;
    }

    /** Discovery socket: broadcast enabled, 500ms recv timeout (the loop prunes on timeout). */
    constexpr int kDiscoveryRecvTimeoutMs = 500;

    int openDiscoverySocket(int port, const std::string& multicastGroup)
    {
        int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) {
            LOGE("discovery socket: %s", strerror(errno));
            return -1;
        }
        int opt = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt));
        struct timeval tv {};
        tv.tv_sec = kDiscoveryRecvTimeoutMs / 1000;
        tv.tv_usec = (kDiscoveryRecvTimeoutMs % 1000) * 1000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        struct sockaddr_in local {};
        local.sin_family = AF_INET;
        local.sin_port = htons((uint16_t)port);
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        if (::bind(fd, (struct sockaddr*)&local, sizeof(local)) < 0) {
            LOGE("discovery bind %d: %s", port, strerror(errno));
            ::close(fd);
            return -1;
        }
        if (!multicastGroup.empty()) {
            struct ip_mreq mreq {};
            mreq.imr_multiaddr.s_addr = inet_addr(multicastGroup.c_str());
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
            if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
                LOGE("join multicast %s: %s", multicastGroup.c_str(), strerror(errno));
            }
        }
        return fd;
    }

    void closeDiscoverySocket(int fd)
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    int discoverySendTo(int fd, const char* ip, int port, const void* data, size_t length)
    {
        if (fd < 0 || data == nullptr || length == 0) {
            return fd < 0 ? -1 : 0;
        }
        struct sockaddr_in dst {};
        dst.sin_family = AF_INET;
        dst.sin_port = htons((uint16_t)port);
        dst.sin_addr.s_addr = ::inet_addr(ip);
        ssize_t n = ::sendto(fd, data, length, 0, (struct sockaddr*)&dst, sizeof(dst));
        if (n < 0) {
            LOGW("discovery sendto %s:%d: %s", ip, port, strerror(errno));
        }
        return (int)n;
    }

    /** >0 = bytes received, 0 = timeout, -1 = stopped or error */
    int discoveryReceive(int fd, const std::atomic<bool>& running, char* buf, int len,
        std::string* peerIp, int* peerPort)
    {
        if (fd < 0 || !running.load() || buf == nullptr || len <= 0) {
            return -1;
        }
        struct sockaddr_in from {};
        socklen_t fromLen = sizeof(from);
        ssize_t n = ::recvfrom(fd, buf, (size_t)len, 0, (struct sockaddr*)&from, &fromLen);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            return -1;
        }
        if (n == 0) {
            return 0;
        }
        if ((int)n < len) {
            buf[n] = '\0';
        } else {
            buf[len - 1] = '\0';
        }
        if (peerIp != nullptr) {
            char addr[INET_ADDRSTRLEN] = { 0 };
            if (::inet_ntop(AF_INET, &from.sin_addr, addr, sizeof(addr)) != nullptr) {
                peerIp->assign(addr);
            } else {
                peerIp->clear();
            }
        }
        if (peerPort != nullptr) {
            *peerPort = ntohs(from.sin_port);
        }
        return (int)n;
    }

} // namespace

long long LanMessenger::nowMs()
{
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

std::string LanMessenger::sanitize(const std::string& in, size_t maxBytes, bool keepNewlines)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == '|') {
            out.push_back(' ');   // separator would break the field layout
        } else if (c == '\n' || c == '\r') {
            if (keepNewlines) {
                out.push_back((char)c);
            } else {
                out.push_back(' ');
            }
        } else {
            out.push_back((char)c);
        }
    }
    // Trim on a UTF-8 boundary: cutting by byte would split a multi-byte character into garbage
    if (out.size() > maxBytes) {
        size_t end = maxBytes;
        while (end > 0 && ((unsigned char)out[end] & 0xC0) == 0x80) {
            --end;
        }
        out.resize(end);
    }
    return out;
}

LanMessenger::LanMessenger() = default;

void LanMessenger::setDiscoveryPort(int port)
{
    m_discoveryPort = (port > 0) ? port : LAN_DISCOVERY_PORT;
}

void LanMessenger::setDiscoveryAddress(const std::string& addr)
{
    std::lock_guard<std::mutex> lock(m_configMutex);
    m_discoveryAddress = addr.empty() ? "255.255.255.255" : addr;
}

LanMessenger::~LanMessenger()
{
    stop();
}

LanMessenger& LanMessenger::instance()
{
    static LanMessenger self;
    return self;
}

static bool isMulticast(const std::string& addr);

int LanMessenger::start(const std::string& name, const std::string& selfIp, int port)
{
    if (m_running.load()) {
        return 1;
    }
    m_device = sanitize(name.empty() ? "Device2Device" : name, LAN_MAX_TEXT);
    m_selfIp = selfIp;
    m_port = port > 0 ? port : LAN_CHAT_PORT;
    // Self id: used to filter out our own announcements (a socket receives what it sends)
    std::ostringstream oss;
    oss << ::getpid() << "-" << std::hex << (unsigned long)::time(nullptr) << "-" << std::rand();
    m_selfId = oss.str();

    // ---- Discovery UDP: broadcast + recv timeout ----
    std::string group;
    {
        std::lock_guard<std::mutex> lock(m_configMutex);
        group = m_discoveryAddress;
    }
    m_discoveryFd = openDiscoverySocket(m_discoveryPort.load(),
        isMulticast(group) ? group : std::string());
    if (m_discoveryFd < 0) {
        LOGE("discovery bind %d fail\n", m_discoveryPort.load());
        return -2;
    }

    // ---- Messaging: KCP over UDP ----
    // One socket on 0.0.0.0:m_port receives from any peer; sendTo() creates sessions on demand
    if (m_kcp.init(m_port) < 0) {
        LOGE("kcp init %d fail\n", m_port);
        closeDiscoverySocket(m_discoveryFd);
        m_discoveryFd = -1;
        return -4;
    }
    m_kcp.setRecvCallback(&LanMessenger::onKcpMessage, this);

    m_running.store(true);
    {
        std::lock_guard<std::mutex> lock(m_threadMutex);
        m_kcpThread = new std::thread([this]() { kcpLoop(); });
        m_announceThread = new std::thread([this]() { announceLoop(); });
        m_discoveryThread = new std::thread([this]() { discoveryLoop(); });
        m_sendThread = new std::thread([this]() { sendLoop(); });
    }

    pushEvent(LAN_PEER, "PCL");
    pushEvent(LAN_MESSAGE,
        "MLN|" + m_selfIp + "|" + std::to_string(m_port) + "|" + m_device);
    LOGI("LAN messenger started: name=%s self=%s chat=%d discovery=%d\n",
        m_device.c_str(), m_selfIp.c_str(), m_port, m_discoveryPort.load());
    return 0;
}

void LanMessenger::stop()
{
    // Called from a worker callback: joining that thread from itself would deadlock,
    // so hand teardown to a reaper; the caller exits its loop and gets joined there.
    {
        const auto self = std::this_thread::get_id();
        std::lock_guard<std::mutex> lock(m_threadMutex);
        const bool onWorker =
            (m_kcpThread != nullptr && m_kcpThread->get_id() == self)
            || (m_announceThread != nullptr && m_announceThread->get_id() == self)
            || (m_discoveryThread != nullptr && m_discoveryThread->get_id() == self)
            || (m_sendThread != nullptr && m_sendThread->get_id() == self);
        if (onWorker) {
            std::thread([this]() { stop(); }).detach();
            return;
        }
    }

    std::lock_guard<std::mutex> threadLock(m_threadMutex);
    if (!m_running.load()) {
        return;
    }
    m_running.store(false);
    // m_running=false makes discoveryReceive() return at once, so discoveryLoop does not
    // have to wait out a full timeout

    if (m_announceThread != nullptr) {
        if (m_announceThread->joinable()) m_announceThread->join();
        delete m_announceThread;
        m_announceThread = nullptr;
    }
    if (m_discoveryThread != nullptr) {
        if (m_discoveryThread->joinable()) m_discoveryThread->join();
        delete m_discoveryThread;
        m_discoveryThread = nullptr;
    }
    // ---- Stop the send thread ----
    // Wake the idle send loop at once; in-flight sends run on their own thread and
    // exit after KCP is stopped, so they never touch a released socket
    m_outCv.notify_one();
    if (m_sendThread != nullptr) {
        if (m_sendThread->joinable()) m_sendThread->join();
        delete m_sendThread;
        m_sendThread = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(m_outMutex);
        m_outbox.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        // No MUD events here: the peer list is going away with the session anyway
        m_pending.clear();
        m_seenIds.clear();
        m_seenOrder.clear();
        m_frags.clear();
    }

    // ---- Stop the KCP socket ----
    // stop() makes the loop return inside one tick (recvfrom is non-blocking and the loop
    // sleeps 1ms), so the join does not have to wait out a timeout. destroy() then releases
    // every ikcp session and closes the socket.
    m_kcp.stop();
    if (m_kcpThread != nullptr) {
        if (m_kcpThread->joinable()) m_kcpThread->join();
        delete m_kcpThread;
        m_kcpThread = nullptr;
    }
    m_kcp.destroy();

    // Close sockets only once the threads are gone, so nobody is still using them
    closeDiscoverySocket(m_discoveryFd);
    m_discoveryFd = -1;

    {
        std::lock_guard<std::mutex> lock(m_peerMutex);
        m_peers.clear();
    }
    LOGI("LAN messenger stopped\n");
}

void LanMessenger::pushEvent(int type, const std::string& text)
{
    Message::instance().setMessage(text, (MASSAGER)type);
}

void LanMessenger::announceOnce()
{
    std::string payload = std::string(kAnnounce) + "|" + m_selfId + "|"
        + sanitize(m_device, LAN_MAX_TEXT) + "|" + std::to_string(m_port);
    // Global and /24 broadcast: some networks block 255.255.255.255
    discoverySendTo(m_discoveryFd, "255.255.255.255", m_discoveryPort.load(),
        payload.data(), payload.size());

    struct in_addr self {};
    if (!m_selfIp.empty() && inet_pton(AF_INET, m_selfIp.c_str(), &self) == 1) {
        uint32_t host = ntohl(self.s_addr);
        uint32_t bcast = (host & 0xFFFFFF00u) | 0x000000FFu;
        struct in_addr bc {};
        bc.s_addr = htonl(bcast);
        char buf[INET_ADDRSTRLEN] = { 0 };
        if (inet_ntop(AF_INET, &bc, buf, sizeof(buf)) != nullptr
            && bcast != 0xFFFFFFFFu) {
            discoverySendTo(m_discoveryFd, buf, m_discoveryPort.load(), payload.data(), payload.size());
        }
    }
    // Unicast to known peers too: AP isolation may block broadcasts, and APs buffer unicast
    // for sleeping devices; peers that already know us won't reply, so no extra traffic
    std::vector<std::string> targets;
    {
        std::lock_guard<std::mutex> lock(m_peerMutex);
        targets.reserve(m_peers.size());
        for (auto& kv : m_peers) {
            targets.push_back(kv.second.ip);
        }
    }
    for (const auto& ip : targets) {
        if (!ip.empty() && ip != m_selfIp) {
            discoverySendTo(m_discoveryFd, ip.c_str(), m_discoveryPort.load(), payload.data(), payload.size());
        }
    }
    // Optional multicast/unicast target when broadcasts are filtered; skip if empty or broadcast
    std::string extraAddr;
    {
        std::lock_guard<std::mutex> lock(m_configMutex);
        extraAddr = m_discoveryAddress;
    }
    if (!extraAddr.empty() && extraAddr != "255.255.255.255") {
        discoverySendTo(m_discoveryFd, extraAddr.c_str(), m_discoveryPort.load(), payload.data(), payload.size());
    }
}

void LanMessenger::replyOnce(const std::string& ip)
{
    if (!m_running.load() || ip.empty() || ip == m_selfIp) {
        return;
    }
    std::string payload = std::string(kReply) + "|" + m_selfId + "|"
        + sanitize(m_device, LAN_MAX_TEXT) + "|" + std::to_string(m_port);
    discoverySendTo(m_discoveryFd, ip.c_str(), m_discoveryPort.load(), payload.data(), payload.size());
}

void LanMessenger::announceLoop()
{
    // Burst three announcements 200ms apart: the first is often lost to WiFi sleep/filtering
    for (int i = 0; i < 3 && m_running.load(); ++i) {
        announceOnce();
        if (i < 2) {
            lanSleepMs(200);
        }
    }
    while (m_running.load()) {
        for (int i = 0; i < LAN_ANNOUNCE_INTERVAL_MS / 100 && m_running.load(); ++i) {
            lanSleepMs(100);
        }
        if (m_running.load()) {
            announceOnce();
        }
    }
}

static bool isMulticast(const std::string& addr)
{
    struct in_addr a {};
    if (addr.empty() || inet_pton(AF_INET, addr.c_str(), &a) != 1) return false;
    uint32_t h = ntohl(a.s_addr);
    return (h >> 28) == 0x0Eu;   // 224.0.0.0/4
}

bool LanMessenger::onDiscoveryPacket(const std::string& payload, const std::string& fromIp)
{
    std::vector<std::string> parts = split(payload, '|', 4);
    if (parts.size() < 4) {
        return false;
    }
    const bool isAnnounce = (parts[0] == kAnnounce);
    if (!isAnnounce && parts[0] != kReply) {
        return false;
    }
    const std::string& id = parts[1];
    const std::string& name = parts[2];
    int port = ::atoi(parts[3].c_str());
    if (id == m_selfId || port <= 0) {
        return false;   // our own broadcast, received back from the socket
    }
    // Two instances on one machine: skip the local peer too, or we show up as ourselves
    if (fromIp == m_selfIp) {
        return false;
    }

    bool isNew = false;
    {
        std::lock_guard<std::mutex> lock(m_peerMutex);
        std::string key = fromIp + ":" + std::to_string(port);
        auto it = m_peers.find(key);
        isNew = (it == m_peers.end());
        if (isNew) {
            LanPeer peer;
            peer.ip = fromIp;
            peer.port = port;
            peer.name = name;
            peer.lastSeenMs = nowMs();
            m_peers[key] = peer;
        } else {
            it->second.lastSeenMs = nowMs();
            if (it->second.name != name) {
                it->second.name = name;
            }
        }
    }
    // Reply only to announcements: a newcomer learns the whole table in one round-trip.
    // Replies never cascade, or two peers would ping-pong forever.
    if (isAnnounce && isNew) {
        replyOnce(fromIp);
    }
    // Report only new peers: a broadcast every second would flood the event queue
    if (isNew) {
        pushEvent(LAN_PEER, "PAD|" + fromIp + "|" + std::to_string(port) + "|" + name);
    }
    return true;
}

void LanMessenger::pruneLocked(long long now)
{
    for (auto it = m_peers.begin(); it != m_peers.end();) {
        if (now - it->second.lastSeenMs > LAN_PEER_TIMEOUT_MS) {
            pushEvent(LAN_PEER,
                "PDL|" + it->second.ip + "|" + std::to_string(it->second.port)
                + "|" + it->second.name);
            it = m_peers.erase(it);
        } else {
            ++it;
        }
    }
}

void LanMessenger::pushPeersLocked()
{
    for (auto& kv : m_peers) {
        pushEvent(LAN_PEER, "PAD|" + kv.second.ip + "|" + std::to_string(kv.second.port)
            + "|" + kv.second.name);
    }
}

void LanMessenger::discoveryLoop()
{
    char buffer[LAN_RECV_BUF];
    long long lastPruneMs = nowMs();
    while (m_running.load()) {
        std::string fromIp;
        int fromPort = 0;
        int n = discoveryReceive(m_discoveryFd, m_running, buffer,
            sizeof(buffer) - 1, &fromIp, &fromPort);
        if (n < 0) {
            // -1 can be a transient UDP error (ECONNREFUSED etc.); retrying keeps discovery alive
            if (!m_running.load()) {
                break;
            }
            LOGW("discovery recv error (%s), retry\n", strerror(errno));
            lanSleepMs(300);
            continue;
        }
        if (n == 0) {
            // Nothing arrived before the timeout: prune stale peers, then go back to recvfrom
            std::lock_guard<std::mutex> lock(m_peerMutex);
            lastPruneMs = nowMs();
            pruneLocked(lastPruneMs);
            continue;
        }
        onDiscoveryPacket(std::string(buffer, (size_t)n), fromIp);
        // Prune at least once a second even while packets keep arriving
        long long now = nowMs();
        if (now - lastPruneMs >= 1000) {
            std::lock_guard<std::mutex> lock(m_peerMutex);
            lastPruneMs = now;
            pruneLocked(now);
        }
    }
}

void LanMessenger::kcpLoop()
{
    // startServer() blocks in runLoop(), so it needs its own thread. If it returns while
    // still running (socket error), restart it: otherwise the UI shows "listening"
    // while nothing can be received, with no way to recover without relaunching.
    bool started = false;
    while (m_running.load()) {
        if (started) {
            lanSleepMs(500);
            if (!m_running.load()) {
                break;
            }
            if (m_kcp.init(m_port) < 0) {
                LOGW("LAN kcp restart: init %d fail, retry\n", m_port);
                continue;
            }
        }
        started = true;
        m_kcp.startServer();
        if (m_running.load()) {
            LOGW("LAN kcp loop returned while running: restarting\n");
            m_kcp.destroy();
        }
    }
    LOGI("LAN kcp loop exit\n");
}

void LanMessenger::touchPeer(const std::string& ip, int port, const std::string& name)
{
    // A peer that is missing from the discovery table (it may not be announcing) is recorded
    // too, so a reply can go straight back
    std::lock_guard<std::mutex> lock(m_peerMutex);
    std::string key = ip + ":" + std::to_string(port);
    auto it = m_peers.find(key);
    if (it == m_peers.end()) {
        LanPeer peer;
        peer.ip = ip;
        peer.port = port;
        peer.name = name;
        peer.lastSeenMs = nowMs();
        m_peers[key] = peer;
        pushEvent(LAN_PEER, "PAD|" + ip + "|" + std::to_string(port) + "|" + name);
    } else {
        it->second.lastSeenMs = nowMs();
        it->second.name = name;
    }
}

void LanMessenger::queueAck(const std::string& ip, int port, unsigned long long id)
{
    std::lock_guard<std::mutex> lock(m_outMutex);
    LanOutgoing ack;
    ack.ip = ip;
    ack.port = port;
    ack.id = id;
    ack.type = 'A';
    m_outbox.push_back(ack);
    m_outCv.notify_one();
}

void LanMessenger::onKcpMessage(const char* data, int len, const char* peerIp, int peerPort,
    void* user)
{
    if (user == nullptr || data == nullptr || len <= 0) {
        return;
    }
    auto* self = static_cast<LanMessenger*>(user);
    // KCP delivers exactly the bytes the peer passed to ikcp_send(); use len
    self->handleWire(std::string(data, (size_t)len),
        (peerIp != nullptr) ? std::string(peerIp) : std::string(), peerPort);
}

void LanMessenger::handleWire(const std::string& text, const std::string& peerIp, int peerPort)
{
    if (peerIp.empty()) {
        return;
    }
    // peerIp/peerPort are fallback: the port in the packet body is authoritative

    std::string magic = std::string(kMsgMagic) + "|";
    if (text.size() > magic.size() && text.compare(0, magic.size(), magic) == 0) {
        // WMS|type|id|device|ip|port|selfId|body
        std::vector<std::string> parts = split(text, '|', 8);
        if (parts.size() < 7) {
            return;
        }
        char type = parts[1].empty() ? 'C' : parts[1][0];
        unsigned long long id = ::strtoull(parts[2].c_str(), nullptr, 10);
        const std::string& name = parts[3];
        const std::string& fromIp = parts[4];
        int fromPort = ::atoi(parts[5].c_str());
        // 8 fields = selfId present, body last; 7 fields = body at parts[6]
        const std::string& selfId = parts.size() >= 8 ? parts[6] : kEmpty;
        const std::string& body = parts.size() >= 8 ? parts[7] : parts[6];
        if (fromIp.empty()) {
            return;
        }
        // A peer that does not report a port is assumed to listen where we do
        if (fromPort <= 0) {
            fromPort = (peerPort > 0) ? peerPort : m_port;
        }

        if (type == 'A') {
            bool wasWaiting = false;
            {
                std::lock_guard<std::mutex> lock(m_pendingMutex);
                wasWaiting = m_pending.erase(id) > 0;
            }
            if (wasWaiting) {
                pushEvent(LAN_MESSAGE, "MDV|" + fromIp + "|" + std::to_string(id));
            }
            touchPeer(fromIp, fromPort, name);
            return;
        }

        onMessageComplete(type, id, name, fromIp, fromPort, body, selfId);
        return;
    }

    std::string fragMagic = std::string(kFragMagic) + "|";
    if (text.size() > fragMagic.size() && text.compare(0, fragMagic.size(), fragMagic) == 0) {
        // WFR|type|id|seq|total|device|ip|port|selfId|chunk
        std::vector<std::string> parts = split(text, '|', 10);
        if (parts.size() < 9) {
            return;
        }
        char type = parts[1].empty() ? 'C' : parts[1][0];
        unsigned long long id = ::strtoull(parts[2].c_str(), nullptr, 10);
        int seq = ::atoi(parts[3].c_str());
        int total = ::atoi(parts[4].c_str());
        const std::string& name = parts[5];
        const std::string& fromIp = parts[6];
        int fromPort = ::atoi(parts[7].c_str());
        const std::string& selfId = parts.size() >= 10 ? parts[8] : kEmpty;
        const std::string& body = parts.size() >= 10 ? parts[9] : parts[8];
        // seq/total are checked before anything is stored: a bogus total would otherwise make
        // us allocate an arbitrary number of slots
        if (fromIp.empty() || total <= 0 || total > LAN_MAX_FRAGS || seq < 0 || seq >= total) {
            return;
        }
        if (fromPort <= 0) {
            fromPort = (peerPort > 0) ? peerPort : m_port;
        }
        assembleFragment(type, id, seq, total, name, fromIp, fromPort, body, selfId);
        return;
    }

    // Simple layout: sender name | sender IP | content. No id, so nothing to acknowledge.
    std::vector<std::string> parts = split(text, '|', 3);
    if (parts.size() < 3) {
        return;
    }
    const std::string& name = parts[0];
    const std::string& fromIp = parts[1];
    const std::string& body = parts[2];
    if (fromIp.empty()) {
        return;
    }
    touchPeer(fromIp, m_port, name);
    pushEvent(LAN_MESSAGE, "MRT|" + fromIp + "|" + name + "|" + body);
    LOGI("LAN recv (legacy) from %s (%s): %s\n", fromIp.c_str(), name.c_str(), body.c_str());
}

void LanMessenger::assembleFragment(char type, unsigned long long id, int seq, int total,
    const std::string& name, const std::string& ip, int port,
    const std::string& body, const std::string& selfId)
{
    const std::string key = ip + ":" + std::to_string(id);
    bool complete = false;
    std::string whole;
    char wholeType = type;
    std::string wholeName = name;
    std::string wholeIp = ip;
    int wholePort = port;
    std::string wholeSelfId = selfId;
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        long long now = nowMs();
        pruneFragmentsLocked(now);
        auto it = m_frags.find(key);
        if (it == m_frags.end()) {
            LanFragment frag;
            frag.type = type;
            frag.name = name;
            frag.ip = ip;
            frag.port = port;
            frag.selfId = selfId;
            frag.total = total;
            frag.parts.assign((size_t)total, std::string());
            frag.have = 0;
            frag.updatedMs = now;
            it = m_frags.insert(std::make_pair(key, frag)).first;
        }
        LanFragment& frag = it->second;
        frag.updatedMs = now;
        // A resent whole message repeats a piece: skip it or 'have' overcounts and assembly
        // never finishes
        if (seq < (int)frag.parts.size() && frag.parts[(size_t)seq].empty()) {
            frag.parts[(size_t)seq] = body;
            frag.have++;
        }
        if (frag.have >= frag.total) {
            complete = true;
            for (size_t i = 0; i < frag.parts.size(); ++i) {
                whole += frag.parts[i];
            }
            wholeType = frag.type;
            wholeName = frag.name;
            wholeIp = frag.ip;
            wholePort = frag.port;
            wholeSelfId = frag.selfId;
            m_frags.erase(it);
        }
    }
    if (complete) {
        onMessageComplete(wholeType, id, wholeName, wholeIp, wholePort, whole, wholeSelfId);
    }
}

void LanMessenger::pruneFragmentsLocked(long long nowMs)
{
    for (auto it = m_frags.begin(); it != m_frags.end();) {
        if (nowMs - it->second.updatedMs > LAN_FRAG_TIMEOUT_MS) {
            LOGW("LAN fragment %s expired: %d/%d pieces\n", it->first.c_str(),
                it->second.have, it->second.total);
            it = m_frags.erase(it);
        } else {
            ++it;
        }
    }
}

void LanMessenger::onMessageComplete(char type, unsigned long long id, const std::string& name,
    const std::string& fromIp, int fromPort,
    const std::string& body, const std::string& selfId)
{
    bool fresh = false;
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        // Dedupe by selfId: restarted peers reuse ids, so ip-only dedupe would drop new messages
        fresh = markSeenLocked(selfId.empty() ? fromIp : selfId, id);
    }
    touchPeer(fromIp, fromPort, name);
    // Always ACK, even duplicates: otherwise the peer retries until it reports failure
    // for data we already received
    queueAck(fromIp, fromPort, id);
    if (fresh) {
        const char* event = (type == 'I') ? "MRI"
                          : (type == 'V') ? "MRA" : "MRT";
        pushEvent(LAN_MESSAGE, std::string(event) + "|" + fromIp + "|" + name + "|" + body);
        LOGI("LAN recv %s from %s (%s), %zu bytes\n",
            (type == 'I') ? "image" : (type == 'V') ? "audio" : "text",
            fromIp.c_str(), name.c_str(), body.size());
    }
}

std::string LanMessenger::buildPayload(char type, unsigned long long id,
    const std::string& body) const
{
    std::string payload = std::string(kMsgMagic) + "|" + type + "|"
        + std::to_string(id) + "|" + m_device + "|" + m_selfIp + "|"
        + std::to_string(m_port) + "|" + m_selfId + "|" + body;
    return payload;
}

std::string LanMessenger::buildFragment(char type, unsigned long long id, int seq, int total,
    const std::string& chunk) const
{
    return std::string(kFragMagic) + "|" + type + "|" + std::to_string(id) + "|"
        + std::to_string(seq) + "|" + std::to_string(total) + "|" + m_device + "|"
        + m_selfIp + "|" + std::to_string(m_port) + "|" + m_selfId + "|" + chunk;
}

bool LanMessenger::sendOnce(const std::string& ip, int port, char type,
    unsigned long long id, const std::string& body)
{
    std::string payload = buildPayload(type, id, body);
    if ((int)payload.size() <= LAN_CHUNK_BODY) {
        // sendTo() creates the peer's session on demand if this is our first message to it
        return m_kcp.sendMsgTo(ip.c_str(), port, payload.data(), (int)payload.size()) >= 0;
    }

    // Split the body only (each piece carries its own header); ikcp_send() rejects ~170KB+ bodies
    int total = (int)((body.size() + LAN_CHUNK_BODY - 1) / LAN_CHUNK_BODY);
    if (total < 1) {
        total = 1;
    }
    if (total > LAN_MAX_FRAGS) {
        LOGE("LAN send %s: %zu bytes needs %d pieces, over the cap\n", ip.c_str(),
            body.size(), total);
        return false;
    }
    bool ok = true;
    for (int seq = 0; seq < total; ++seq) {
        size_t off = (size_t)seq * (size_t)LAN_CHUNK_BODY;
        size_t len = body.size() - off;
        if (len > (size_t)LAN_CHUNK_BODY) {
            len = (size_t)LAN_CHUNK_BODY;
        }
        std::string piece = buildFragment(type, id, seq, total, body.substr(off, len));
        if (m_kcp.sendMsgTo(ip.c_str(), port, piece.data(), (int)piece.size()) < 0) {
            ok = false;
        }
    }
    return ok;
}

unsigned long long LanMessenger::enqueue(char type, const std::string& ip, int port,
    const std::string& body)
{
    unsigned long long id = 0;
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        id = m_nextId++;
    }
    {
        std::lock_guard<std::mutex> lock(m_outMutex);
        LanOutgoing out;
        out.ip = ip;
        out.port = port;
        out.body = body;
        out.id = id;
        out.type = type;
        m_outbox.push_back(out);
    }
    m_outCv.notify_one();
    return id;
}

int LanMessenger::sendChatText(const std::string& ip, int port, const std::string& text)
{
    if (ip.empty() || port <= 0) {
        return -1;
    }
    std::string body = sanitize(text, LAN_MAX_CHAT_TEXT, true);
    if (body.empty()) {
        return -1;
    }
    unsigned long long id = enqueue('C', ip, port, body);
    // The bubble appears right away in "sending" state; MDV / MUD follow.
    pushEvent(LAN_MESSAGE,
        "MST|" + ip + "|" + std::to_string(id) + "|" + body);
    return 0;
}

int LanMessenger::sendImage(const std::string& ip, int port, const std::string& base64)
{
    if (ip.empty() || port <= 0 || base64.empty()) {
        return -1;
    }
    if ((int)base64.size() > LAN_MAX_IMAGE_CHARS) {
        return -4;
    }
    for (unsigned char c : base64) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
        if (!ok) {
            return -3;
        }
    }
    unsigned long long id = enqueue('I', ip, port, base64);
    pushEvent(LAN_MESSAGE, "MSI|" + ip + "|" + std::to_string(id));
    return 0;
}

int LanMessenger::sendAudio(const std::string& ip, int port, const std::string& base64)
{
    if (ip.empty() || port <= 0 || base64.empty()) {
        return -1;
    }
    if ((int)base64.size() > LAN_MAX_IMAGE_CHARS) {
        return -4;
    }
    for (unsigned char c : base64) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
        if (!ok) {
            return -3;
        }
    }
    unsigned long long id = enqueue('V', ip, port, base64);
    pushEvent(LAN_MESSAGE, "MSA|" + ip + "|" + std::to_string(id));
    return 0;
}

bool LanMessenger::markSeenLocked(const std::string& sender, unsigned long long id)
{
    std::string key = sender + ":" + std::to_string(id);
    if (m_seenIds.count(key) > 0) {
        return false;   // resend: ACK was lost and the peer sent it again
    }
    m_seenIds.insert(key);
    m_seenOrder.push_back(key);
    while ((int)m_seenOrder.size() > LAN_SEEN_CAP) {
        m_seenIds.erase(m_seenOrder.front());
        m_seenOrder.pop_front();
    }
    return true;
}

/** Snapshot -> send -> write back, all on sendLoop(): concurrent sends reorder messages
    on the same KCP session (ikcp_send() only queues segments and returns immediately) */
bool LanMessenger::sendOnceById(unsigned long long id)
{
    LanPending snapshot;
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        auto it = m_pending.find(id);
        if (it == m_pending.end()) {
            return false;
        }
        snapshot = it->second;
    }
    bool ok = sendOnce(snapshot.ip, snapshot.port, snapshot.type, id, snapshot.body);
    long long now = nowMs();
    std::lock_guard<std::mutex> lock(m_pendingMutex);
    auto it = m_pending.find(id);
    if (it == m_pending.end()) {
        return ok;   // ACK arrived while sending
    }
    it->second.inFlight = false;
    if (ok) {
        it->second.waitingAck = true;
        long long timeout = (snapshot.type == 'I' || snapshot.type == 'V')
            ? LAN_IMAGE_ACK_TIMEOUT_MS : LAN_ACK_TIMEOUT_MS;
        it->second.dueMs = now + timeout;
    } else {
        it->second.waitingAck = false;
        it->second.dueMs = now + LAN_RETRY_DELAY_MS;
    }
    return ok;
}

std::vector<unsigned long long> LanMessenger::serviceDueLocked(long long nowMs)
{
    std::vector<unsigned long long> retry;
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        LanPending& p = it->second;
        if (p.inFlight || nowMs < p.dueMs) {
            ++it;
            continue;
        }
        if (p.attempt >= LAN_SEND_MAX_ATTEMPTS) {
            if (p.waitingAck) {
                pushEvent(LAN_MESSAGE, "MUD|" + p.ip + "|" + std::to_string(p.id)
                    + "|对方未确认");
            } else {
                pushEvent(LAN_MESSAGE, "MSF|" + p.ip + "|" + std::to_string(p.id)
                    + "|连不上对端");
            }
            it = m_pending.erase(it);
            continue;
        }
        p.attempt++;
        p.inFlight = true;
        retry.push_back(p.id);
        ++it;
    }
    return retry;
}

void LanMessenger::sendLoop()
{
    while (m_running.load()) {
        std::deque<LanOutgoing> batch;
        {
            std::unique_lock<std::mutex> lock(m_outMutex);
            // Wake up every 200ms even with nothing queued, so the pending list gets serviced
            m_outCv.wait_for(lock, std::chrono::milliseconds(200),
                [this]() { return !m_outbox.empty() || !m_running.load(); });
            batch.swap(m_outbox);
        }
        long long now = nowMs();
        std::vector<unsigned long long> retry;
        std::vector<LanOutgoing> acks;
        {
            std::lock_guard<std::mutex> lock(m_pendingMutex);
            for (const LanOutgoing& out : batch) {
                if (out.type == 'A') {
                    acks.push_back(out);
                    continue;
                }
                LanPending p;
                p.ip = out.ip;
                p.port = out.port;
                p.body = out.body;
                p.id = out.id;
                p.type = out.type;
                // Send straight away: attempt is bumped and inFlight set by serviceDueLocked
                p.attempt = 0;
                p.dueMs = now;
                m_pending[p.id] = p;
            }
            retry = serviceDueLocked(now);
        }
        // Send outside locks in a fixed order: ACKs first, then data by id (map order)
        for (const LanOutgoing& ack : acks) {
            sendOnce(ack.ip, ack.port, 'A', ack.id, std::string());
        }
        for (unsigned long long id : retry) {
            sendOnceById(id);
        }
    }
    LOGI("LAN send loop exit\n");
}

void LanMessenger::refresh()
{
    if (!m_running.load()) {
        return;
    }
    announceOnce();
    std::lock_guard<std::mutex> lock(m_peerMutex);
    pushEvent(LAN_PEER, "PCL");
    pushPeersLocked();
}
