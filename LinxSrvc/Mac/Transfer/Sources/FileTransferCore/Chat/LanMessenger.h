#pragma once
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "KcpSocket.h"

/** Fixed discovery port so peers on the same LAN can find each other */
#define LAN_DISCOVERY_PORT 39001
/** Default chat port; the caller may override it */
#define LAN_CHAT_PORT 39000
/** Peer timeout: long enough to survive WiFi sleep, where broadcasts get filtered */
#define LAN_PEER_TIMEOUT_MS 45000
/** Send attempts; KCP handles packet loss, so failure here usually means the peer is gone */
#define LAN_SEND_MAX_ATTEMPTS 3
/** Wait for the peer's ACK before resending */
#define LAN_ACK_TIMEOUT_MS 3000
/** Pause after a failed send */
#define LAN_RETRY_DELAY_MS 1500
/** Max body per KCP message; 32KB ≈ 24 KCP segments, keeps each send well within the window */
#define LAN_CHUNK_BODY (32 * 1024)
/** Sanity cap on pieces per message */
#define LAN_MAX_FRAGS 64
/** Max chat text the fragment protocol can carry; device names keep the smaller LAN_MAX_TEXT */
#define LAN_MAX_CHAT_TEXT (LAN_CHUNK_BODY * LAN_MAX_FRAGS)
/** Images are far larger than text; give them time to arrive and be reassembled */
#define LAN_IMAGE_ACK_TIMEOUT_MS 15000
/** How long a half-assembled message is kept */
#define LAN_FRAG_TIMEOUT_MS 30000
/** Max base64 image size; callers must compress before sending */
#define LAN_MAX_IMAGE_CHARS (256 * 1024)

struct LanPeer {
    std::string ip;
    int port = 0;
    std::string name;
    long long lastSeenMs = 0;
};

/** One message waiting to go out */
struct LanOutgoing {
    std::string ip;
    int port = 0;
    std::string body;
    unsigned long long id = 0;
    /** 'C' chat (ACK required), 'A' ACK (never acked itself) */
    char type = 'C';
};

/** Sent-but-unacked or failed-and-retrying message */
struct LanPending {
    std::string ip;
    int port = 0;
    std::string body;
    unsigned long long id = 0;
    /** 'C' chat, 'I' image (older peers) */
    char type = 'C';
    int attempt = 0;
    /** when to act next: resend or give up */
    long long dueMs = 0;
    /** true = waiting for ACK, false = last send failed */
    bool waitingAck = false;
    /** true while sending, so it is not scheduled twice */
    bool inFlight = false;
};

/** One message being reassembled; key = "ip:id" */
struct LanFragment {
    /** 'C' chat, 'I' image */
    char type = 'C';
    std::string name;
    std::string ip;
    int port = 0;
    /** sender's session id, carried through to dedupe (see kMsgMagic) */
    std::string selfId;
    int total = 0;
    /** empty slot = piece not arrived yet */
    std::vector<std::string> parts;
    int have = 0;
    long long updatedMs = 0;
};

/**
 * LAN text messaging: UDP broadcast discovery + KCP-over-UDP messaging.
 * One socket bound to 0.0.0.0:port serves all peers, with one ikcp session per address.
 * Peer/message events go out through the Message sink.
 */
class LanMessenger {
public:
    static LanMessenger& instance();

    /** @param name device name sent as `device`; selfIp filters self; port = KCP bind port */
    int start(const std::string& name, const std::string& selfIp, int port);
    void stop();
    /** Discovery port; override before start() for a second local instance */
    void setDiscoveryPort(int port);
    /** Discovery target: broadcast (default), multicast (also joins the group) or unicast */
    void setDiscoveryAddress(const std::string& addr);
    /** Announce now and re-push the peer table via CLEAR + ADD */
    void refresh();
    /** Queue a text message to a peer */
    int sendChatText(const std::string& ip, int port, const std::string& text);
    /** Queue a base64 image to a peer (must already be compressed by the caller) */
    int sendImage(const std::string& ip, int port, const std::string& base64);
    /** Queue a base64 AAC voice memo to a peer (same size cap as images) */
    int sendAudio(const std::string& ip, int port, const std::string& base64);

private:
    LanMessenger();
    ~LanMessenger();
    LanMessenger(const LanMessenger&) = delete;
    LanMessenger& operator=(const LanMessenger&) = delete;

    void announceLoop();
    void discoveryLoop();
    /** Drains the outbox on a worker thread so large sends never block the caller */
    void sendLoop();
    /** Runs KcpSocket's blocking loop in its own thread; restarts if it ever returns */
    void kcpLoop();
    /** KCP receive callback; queues events through the thread-safe Message sink */
    static void onKcpMessage(const char* data, int len, const char* peerIp, int peerPort,
        void* user);
    /** Handles one wire payload: WM (whole) or WF (piece) */
    void handleWire(const std::string& payload, const std::string& fromIp, int fromPort);
    /** Stores one piece and assembles the whole when the last one arrives */
    void assembleFragment(char type, unsigned long long id, int seq, int total,
        const std::string& name, const std::string& ip, int port,
        const std::string& body, const std::string& selfId);
    /** Drops incomplete messages (caller holds m_pendingMutex) */
    void pruneFragmentsLocked(long long nowMs);
    /** Common tail of both receive paths: dedupe, remember peer, ACK, report */
    void onMessageComplete(char type, unsigned long long id, const std::string& name,
        const std::string& fromIp, int fromPort, const std::string& body,
        const std::string& selfId);

    void announceOnce();
    /** Unicast a reply to a peer we don't know yet, so it needn't wait for the next broadcast */
    void replyOnce(const std::string& ip);
    /** Parses one announcement or reply; false if ours or malformed */
    bool onDiscoveryPacket(const std::string& payload, const std::string& fromIp);
    void pruneLocked(long long nowMs);
    void pushPeersLocked();
    void pushEvent(int type, const std::string& text);

    /** WMS|type|id|device|ip|port|selfId|body */
    std::string buildPayload(char type, unsigned long long id, const std::string& body) const;
    /** WFR|type|id|seq|total|device|ip|port|selfId|chunk */
    std::string buildFragment(char type, unsigned long long id, int seq, int total,
        const std::string& chunk) const;
    /** Sends one message, splitting the body when needed */
    bool sendOnce(const std::string& ip, int port, char type, unsigned long long id,
        const std::string& body);
    /** Marks due entries for retry or gives up; returns ids to send */
    std::vector<unsigned long long> serviceDueLocked(long long nowMs);

    /** Sends one queued message synchronously on sendLoop() to keep message order */
    bool sendOnceById(unsigned long long id);
    /** Remembers a received id so a resend is not displayed twice */
    bool markSeenLocked(const std::string& sender, unsigned long long id);
    /** Records or refreshes a peer */
    void touchPeer(const std::string& ip, int port, const std::string& name);
    /** Queues an ACK for a received chat message */
    void queueAck(const std::string& ip, int port, unsigned long long id);
    /** Assigns the next id and queues the message */
    unsigned long long enqueue(char type, const std::string& ip, int port,
        const std::string& body);

    static long long nowMs();
    /** Replaces delimiters and trims at maxBytes; chat bodies also keep line breaks */
    static std::string sanitize(const std::string& in, size_t maxBytes,
                                bool keepNewlines = false);

    std::atomic<bool> m_running;
    std::string m_device;
    std::string m_selfIp;
    std::string m_selfId;
    int m_port{ LAN_CHAT_PORT };
    /** Atomic: announce thread reads it without a lock */
    std::atomic<int> m_discoveryPort{ LAN_DISCOVERY_PORT };
    /** Guarded by m_configMutex against the announce thread */
    mutable std::mutex m_configMutex;
    std::string m_discoveryAddress{ "239.255.88.2" };

    /** Discovery UDP socket (0.0.0.0:m_discoveryPort) */
    int m_discoveryFd = -1;

    std::thread* m_announceThread{ nullptr };
    std::thread* m_discoveryThread{ nullptr };
    std::thread* m_sendThread{ nullptr };
    std::thread* m_kcpThread{ nullptr };
    /** Guards the worker-thread pointers */
    mutable std::mutex m_threadMutex;
    /** Created in start(), torn down in stop() */
    KcpSocket m_kcp;

    mutable std::mutex m_peerMutex;
    /** key = "ip:port" */
    std::map<std::string, LanPeer> m_peers;

    /** Outbox: sendChatText() appends, sendLoop() does the work */
    std::mutex m_outMutex;
    std::condition_variable m_outCv;
    std::deque<LanOutgoing> m_outbox;

    /** Guards pending messages and displayed ids below */
    std::mutex m_pendingMutex;
    /** key = message id */
    std::map<unsigned long long, LanPending> m_pending;
    /** "ip:id" already shown, capped at LAN_SEEN_CAP */
    std::set<std::string> m_seenIds;
    std::deque<std::string> m_seenOrder;
    /** "ip:id" still being reassembled */
    std::map<std::string, LanFragment> m_frags;
    unsigned long long m_nextId{ 1 };
};
