// ChatBridge.cpp — C wrapper around the LanMessenger singleton.

#include "ChatBridge.h"
#include "Chat/message/Message.h"
#include "Chat/LanMessenger.h"
#include <mutex>
#include <string>

namespace {

struct EventSink {
    FT_ChatEventCallback callback = nullptr;
    void* userData = nullptr;
};

std::mutex g_sinkMutex;
EventSink g_sink;

void eventTrampoline(void* /*userData*/, int type, const char* message)
{
    EventSink sink;
    {
        std::lock_guard<std::mutex> lock(g_sinkMutex);
        sink = g_sink;
    }
    if (sink.callback != nullptr && message != nullptr) {
        sink.callback(sink.userData, (int32_t)type, message);
    }
}

} // namespace

void ft_chat_set_event_callback(FT_ChatEventCallback callback, void* userData)
{
    std::lock_guard<std::mutex> lock(g_sinkMutex);
    g_sink.callback = callback;
    g_sink.userData = userData;
    Message::instance().setSink(callback != nullptr ? eventTrampoline : nullptr, nullptr);
}

int ft_chat_start(const char* name, const char* selfIp, uint16_t chatPort,
                  uint16_t discoveryPort, const char* discoveryAddress)
{
    LanMessenger& messenger = LanMessenger::instance();
    messenger.setDiscoveryPort(discoveryPort > 0 ? discoveryPort : LAN_DISCOVERY_PORT);
    messenger.setDiscoveryAddress(discoveryAddress != nullptr ? discoveryAddress : "");
    return messenger.start(name != nullptr ? name : "",
                           selfIp != nullptr ? selfIp : "",
                           chatPort > 0 ? chatPort : LAN_CHAT_PORT);
}

void ft_chat_stop(void)
{
    LanMessenger::instance().stop();
}

int ft_chat_send_text(const char* ip, uint16_t port, const char* text)
{
    if (ip == nullptr || text == nullptr) {
        return -1;
    }
    return LanMessenger::instance().sendChatText(ip, port, text);
}

int ft_chat_send_image(const char* ip, uint16_t port, const char* base64)
{
    if (ip == nullptr || base64 == nullptr) {
        return -1;
    }
    return LanMessenger::instance().sendImage(ip, port, base64);
}

int ft_chat_send_audio(const char* ip, uint16_t port, const char* base64)
{
    if (ip == nullptr || base64 == nullptr) {
        return -1;
    }
    return LanMessenger::instance().sendAudio(ip, port, base64);
}

void ft_chat_refresh(void)
{
    LanMessenger::instance().refresh();
}
