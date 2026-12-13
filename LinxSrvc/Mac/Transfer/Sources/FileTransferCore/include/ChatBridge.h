// ChatBridge.h — C API for the LAN chat stack (KCP over UDP), Swift interop.

#ifndef ChatBridge_h
#define ChatBridge_h

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Event callback (worker thread -> UI thread). type: 1=peer, 2=message.
/// Payload: 3-char verb — 1st char = type (P=peer, M=message), last 2 = function code.
///   peer: PCL | PAD|ip|port|device | PDL|ip|port|device
///   chat: MLN|ip|port|device | MST|ip|id|body | MSI|ip|id
///         MDV|ip|id | MUD|ip|id|detail | MSF|ip|id|detail
///         MRT|ip|device|body | MRI|ip|device|base64
typedef void (*FT_ChatEventCallback)(void* userData, int32_t type, const char* message);

enum {
    FT_CHAT_PEER    = 1,
    FT_CHAT_MESSAGE = 2
};

/// Register the single event sink. Pass NULL to clear.
void ft_chat_set_event_callback(FT_ChatEventCallback callback, void* userData);

/// Start chat. `name` is the device name sent as `device`; ports 0 use defaults.
/// `discoveryAddress` may be broadcast, multicast or unicast; `selfIp` filters our beacons.
/// Returns 0 on success, negative on failure.
int ft_chat_start(const char* name, const char* selfIp, uint16_t chatPort,
                  uint16_t discoveryPort, const char* discoveryAddress);

/// Stop chat and release sockets. Safe when not running.
void ft_chat_stop(void);

/// Queue a text message to `ip:port`. Returns 0 when queued, negative on bad input.
int ft_chat_send_text(const char* ip, uint16_t port, const char* text);

/// Queue a base64 JPEG to `ip:port` (<=256KB, already compressed by the caller).
/// The native side emits MSI|ip|id to bind the bubble, then delivery events by id.
int ft_chat_send_image(const char* ip, uint16_t port, const char* base64);

/// Queue a base64 AAC voice memo to `ip:port` (<=256KB, AAC encoded by the caller).
/// The native side emits MSA|ip|id to bind the bubble, then delivery events by id.
/// The receiver sees MRA|ip|device|base64.
int ft_chat_send_audio(const char* ip, uint16_t port, const char* base64);

/// Broadcast one announcement now and re-push the full peer table.
void ft_chat_refresh(void);

#ifdef __cplusplus
}
#endif

#endif /* ChatBridge_h */
