#include "Message.h"

Message& Message::instance()
{
    static Message self;
    return self;
}

void Message::setSink(ChatMessageSink sink, void* userData)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_sink = sink;
    m_userData = userData;
}

void Message::setMessage(const std::string& message, MASSAGER type)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_sink != nullptr) {
        m_sink(m_userData, (int)type, message.c_str());
    }
}
