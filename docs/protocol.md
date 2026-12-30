# 接口协议（草案）

## collector → 后台：事件回调

collector 收到事件后 POST 到后台配置的回调地址，请求头带 `X-WeCom-Token`。仅支持 HTTP，请使用可信本机地址。后台返回 2xx 视为送达；失败分别等待 1 秒和 2 秒再试，最多共 3 次，后台以 `msg_id` 去重。当前使用 256 条内存等待队列，队满或重试耗尽会记录告警并丢弃事件，退出不保留待发事件。尚未实现持久化送达。

```json
{
  "event": "message.received",
  "client_id": "实例ID",
  "account_id": "当前登录企微账号ID",
  "msg_id": "消息唯一ID",
  "conversation_id": "会话ID（群聊/私聊统一标识）",
  "conversation_type": "group | direct",
  "sender_id": "发送者ID",
  "sender_name": "发送者昵称",
  "msg_type": "text | image | voice | video | file | emotion | link | card | other",
  "content": "文本内容（非文本为空）",
  "media": { "file_name": "", "size": 0, "local_path": "" },
  "at_list": ["被@的成员ID"],
  "timestamp": 0
}
```

其他事件：`account.login`、`account.logout`、`collector.status`（注入成功/失败、版本不支持、helper 断开等，带错误码与原因）。

## 后台 → collector：发送接口

```
POST /api/v1/messages/send
Authorization: Bearer <token>
```

```json
{
  "request_id": "调用方生成的唯一ID，用于对账与防重复发送",
  "client_id": "实例ID",
  "conversation_id": "目标会话ID（指定群聊即填群的会话ID）",
  "msg_type": "text | image | file",
  "content": "文本内容",
  "file_path": "图片/文件本地路径",
  "at_list": ["要@的成员ID，可空"]
}
```

响应必须区分三态，不许只回布尔：

```json
{ "request_id": "...", "status": "accepted | sent | failed", "error_code": "", "error_message": "" }
```

`accepted` 只代表指令已下发；最终送达以异步事件 `message.sent`（带同一 request_id）为准。

## 查询接口

- `GET /api/v1/status`：collector 版本、企微版本、档案版本、各实例登录状态。
- `GET /api/v1/conversations`：会话列表（群/私聊、名称、成员数），供后台注册群聊时选择，避免手填 ID。
- `GET /api/v1/contacts`：联系人列表（内部成员/外部联系人区分）。
