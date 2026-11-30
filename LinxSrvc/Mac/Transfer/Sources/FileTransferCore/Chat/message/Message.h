#ifndef CHAT_MESSAGE_H
#define CHAT_MESSAGE_H

#include <mutex>
#include <string>

// Event kinds pushed by LanMessenger. The explicit values are part of the C
// bridge contract: ChatBridge.h declares FT_CHAT_PEER / FT_CHAT_MESSAGE with
// the same numbers, and the Swift event parser reads them from that header.
// Values never cross the wire or app boundary; other apps number these
// independently and need not match.
enum MASSAGER {
    LAN_PEER = 1,
    LAN_MESSAGE = 2
};

typedef void (*ChatMessageSink)(void* userData, int type, const char* message);

// A single callback sink delivers chat events to the bridge. The sink is
// installed before LanMessenger starts and is called from its worker threads;
// the receiver must marshal to the UI thread.
class Message {
public:
    static Message& instance();

    void setMessage(const std::string& message, MASSAGER type);
    void setSink(ChatMessageSink sink, void* userData);

private:
    Message() = default;
    // Worker threads call setMessage while the sink may be (re)installed
    mutable std::mutex m_mutex;
    ChatMessageSink m_sink = nullptr;
    void* m_userData = nullptr;
};

#endif // CHAT_MESSAGE_H
