#include "Message.h"

Message& Message::instance()
{
    static Message self;
    return self;
}

void Message::setSink(ChatMessageSink sink, void* userData)
{
    m_sink = sink;
    m_userData = userData;
}

void Message::setMessage(const std::string& message, MASSAGER type)
{
    if (m_sink != nullptr) {
        m_sink(m_userData, (int)type, message.c_str());
    }
}
