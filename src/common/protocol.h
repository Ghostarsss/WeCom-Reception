#pragma once

// collector 与 helper 之间的 IPC 协议：命名管道 + 行分隔 JSON。
// 每条消息一行 JSON；指令必须带 request_id，helper 必须回 ack。

namespace wecom {

inline constexpr const char* kPipeName = "\\\\.\\pipe\\wecom-reception";
inline constexpr const char* kTokenFileName = "wecom-reception.token";
inline constexpr const char* kCollectorVersion = "0.1.10";

// helper -> collector 事件
inline constexpr const char* kEventHelperHello = "helper.hello";
inline constexpr const char* kEventAccountLogin = "account.login";
inline constexpr const char* kEventAccountLogout = "account.logout";
inline constexpr const char* kEventMessageReceived = "message.received";
inline constexpr const char* kEventMessageSent = "message.sent";
inline constexpr const char* kEventStatus = "collector.status";

// collector -> helper 指令
inline constexpr const char* kCmdSendMessage = "message.send";
inline constexpr const char* kCmdQueryConversations = "conversations.query";
inline constexpr const char* kCmdQueryContacts = "contacts.query";

// 错误码
inline constexpr const char* kErrProfileNotReady = "PROFILE_HOOK_NOT_READY";
inline constexpr const char* kErrVersionUnsupported = "WECOM_VERSION_UNSUPPORTED";
inline constexpr const char* kErrHelperOffline = "HELPER_OFFLINE";
inline constexpr const char* kErrTimeout = "HELPER_TIMEOUT";

}  // namespace wecom
