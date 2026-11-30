#pragma once
// Vendored KCP (github.com/skywind3000/kcp); ikcp.h lives in the same directory
#include "kcp/ikcp.h"
#include <netinet/in.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

/** UDP receive buffer: ikcp's mtu is 1400, a smaller buffer truncates packets and ikcp_input fails */
#define KCP_UDP_BUF 2048

/** Recycle a peer's session after this long without traffic */
#define KCP_PEER_TIMEOUT_MS 60000

/** Session table cap, so forged packets cannot grow it without bound */
#define KCP_MAX_PEERS 64

/** Minimum KCP packet: the 24-byte header */
#define KCP_MIN_PACKET 24

/**
 * Called when one complete KCP message arrives.
 * data is not NUL-terminated: use len; peerIp/peerPort identify the sender among multiple peers.
 */
typedef void (*KcpRecvCallback)(const char* data, int len, const char* peerIp, int peerPort, void* user);

/** One peer = one KCP session; output's user carries the socket and destination */
struct KcpPeer {
    ikcpcb* kcp = nullptr;
    struct sockaddr_in addr{};
    int sockfd = 0;
    unsigned long lastActiveMs = 0;
};

/**
 * Server-side KCP over UDP: one socket bound to 0.0.0.0 receives from any LAN peer
 * and can send to any address; sessions are created per address + conv.
 */
class KcpSocket {
public:
    KcpSocket();
    ~KcpSocket();

    /** Bind 0.0.0.0:port so any LAN interface can reach us */
    int init(int port);
    /** Blocking loop: update -> input -> recv; caller must run it on its own thread */
    void startServer();
    /** Send one reliable KCP message (session created on first use), safe from any thread */
    int sendMsgTo(const char* ip, int port, const char* data, int len);
    void setRecvCallback(KcpRecvCallback cb, void* user);
    void stop();
    void destroy();

private:
    void runLoop();
    /** Deliver one message decoded by ikcp_recv to the receive callback */
    void handleMessage(KcpPeer* peer, const char* data, int size);
    void notifyRecv(const char* data, int len, const char* peerIp, int peerPort);

    /** Find a session by source address + conv, creating one if needed (caller holds m_lock) */
    KcpPeer* findOrCreatePeerLocked(const struct sockaddr_in& from, IUINT32 conv);
    /** Find a session by ip:port for sendMsgTo, creating one if needed (caller holds m_lock) */
    KcpPeer* findOrCreatePeerByAddrLocked(const char* ip, int port);
    /** Recycle peers idle past the timeout (caller holds m_lock) */
    void prunePeersLocked(unsigned long nowMs);
    void releasePeersLocked();

    std::atomic<bool> m_running;
    int m_port = 0;
    int m_sockfd = 0;
    /** Renewed on each init() so a restarted peer cannot land in an old session */
    IUINT32 m_conv{0};
    /** KCP is not thread-safe: sendMsgTo and the loop's update/input/recv share m_lock */
    mutable std::mutex m_lock;
    KcpRecvCallback m_recvCb;
    void* m_recvUser;
    /** One session per source address + conv */
    std::map<std::string, KcpPeer*> m_peers;
    /** Sessions queued for eviction; released on the run loop only, to avoid UAF */
    std::vector<std::string> m_evictKeys;
};
